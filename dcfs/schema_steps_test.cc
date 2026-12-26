// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How a cache of an older schema is brought to this build's (dcfs/migrate.h,
// SchemaStep): the taking of steps, over made-up ones; and that the steps there
// are make schema.sql of each schema that a release has made
// (dcfs/released_schemas). Whose cache it is, and what else a start does with
// it, is migrate_test's.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/device_id.h"
#include "dcfs/migrate.h"
#include "dcfs/schema.h"
#include "dcfs/sqlite.h"
#include "dcfs/version.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::Not;

absl::StatusOr<sqlite3::Connection> Database() {
  return sqlite3::ConnectionFactory{.path = ":memory:"}.Open();
}

// Each row that `sql` returns, its columns joined.
absl::StatusOr<std::vector<std::string>> Rows(sqlite3::Connection &db,
                                              std::string_view sql,
                                              int columns = 1) {
  std::vector<std::string> rows;
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(sql));
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
    std::vector<std::string> cells;
    cells.reserve(static_cast<size_t>(columns));
    for (int i = 0; i < columns; ++i) {
      cells.push_back(row.ColumnIsNull(i) ? "NULL"
                                          : row.Column<std::string>(i));
    }
    rows.push_back(absl::StrJoin(cells, "|"));
    return absl::OkStatus();
  }));
  return rows;
}

// A table and its version, with rows, as an old schema of made-up steps.
class MadeUpStepsTest : public ::testing::Test {
 protected:
  static constexpr int kOldest = 7;
  static constexpr std::array<SchemaStep, 2> kSteps = {{
      {.from = 7,
       .sql = "ALTER TABLE things ADD COLUMN size INTEGER NOT NULL DEFAULT 3"},
      {.from = 8,
       .sql = "UPDATE things SET size = size + id;"
              "CREATE INDEX things_by_size ON things (size)"},
  }};
  static constexpr int kNewest = 9;

  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(db_, Database());
    ASSERT_THAT(db_.ExecScript(absl::StrCat(
                    "CREATE TABLE cache_state (id INTEGER PRIMARY KEY, "
                    "schema_version INTEGER);"
                    "INSERT INTO cache_state VALUES (1, ",
                    kOldest,
                    ");"
                    "CREATE TABLE things (id INTEGER PRIMARY KEY, name TEXT);"
                    "INSERT INTO things VALUES (10, 'a'), (20, 'b')")),
                IsOk());
  }
  absl::StatusOr<std::vector<std::string>> Things() {
    return Rows(db_,
                "SELECT concat_ws('|', id, name, size) FROM things "
                "ORDER BY id");
  }

  sqlite3::Connection db_;
};

TEST_F(MadeUpStepsTest, AllFromItsVersionOnAreTakenInOrder) {
  ASSERT_THAT(TakeSchemaSteps(db_, kOldest, kSteps), IsOk());
  EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(kNewest));
  EXPECT_THAT(Things(), IsOkAndHolds(ElementsAre("10|a|13", "20|b|23")));
  // At the newest there is nothing to take.
  ASSERT_THAT(TakeSchemaSteps(db_, kNewest, kSteps), IsOk());
  EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(kNewest));
  EXPECT_THAT(Things(), IsOkAndHolds(ElementsAre("10|a|13", "20|b|23")));
}

TEST_F(MadeUpStepsTest, OnlyThoseFromItsVersionOnAreTaken) {
  ASSERT_THAT(TakeSchemaSteps(db_, kOldest, std::span(kSteps).first(1)),
              IsOk());
  EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(kOldest + 1));
  EXPECT_THAT(Things(), IsOkAndHolds(ElementsAre("10|a|3", "20|b|3")));
  ASSERT_THAT(TakeSchemaSteps(db_, kOldest + 1, kSteps), IsOk());
  EXPECT_THAT(Things(), IsOkAndHolds(ElementsAre("10|a|13", "20|b|23")));
}

// One that fails leaves the database as it was before the first, its version
// too: as a crash would, since they are one transaction.
TEST_F(MadeUpStepsTest, AStepThatFailsUndoesThoseBeforeIt) {
  std::array<SchemaStep, 2> steps = kSteps;
  steps[1].sql = "UPDATE things SET size = 0; UPDATE no_such_table SET x = 1";
  EXPECT_THAT(TakeSchemaSteps(db_, kOldest, steps), Not(IsOk()));
  EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(kOldest));
  EXPECT_THAT(Rows(db_, "SELECT name FROM pragma_table_info('things')"),
              IsOkAndHolds(ElementsAre("id", "name")));
  EXPECT_THAT(Rows(db_, "SELECT name FROM things ORDER BY id"),
              IsOkAndHolds(ElementsAre("a", "b")));
  // Or if they leave nowhere to write the version.
  steps[1].sql = "DROP TABLE cache_state";
  EXPECT_THAT(TakeSchemaSteps(db_, kOldest, steps), Not(IsOk()));
  EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(kOldest));
  ASSERT_THAT(TakeSchemaSteps(db_, kOldest, kSteps), IsOk());
  EXPECT_THAT(GetSchemaVersion(db_), IsOkAndHolds(kNewest));
}

// A cache is kept from the first step's schema on; before there is a step, only
// this build's own. (A newer one is refused before this is asked: Migrate.)
TEST_F(MadeUpStepsTest, OlderThanTheFirstStepIsStartedCold) {
  for (int version : {1, kOldest - 1, kNewest + 1}) {
    EXPECT_FALSE(IsKept(version, kNewest, kSteps)) << version;
  }
  for (int version : {kOldest, kOldest + 1, kNewest}) {
    EXPECT_TRUE(IsKept(version, kNewest, kSteps)) << version;
  }
  EXPECT_TRUE(IsKept(kNewest, kNewest, {}));
  EXPECT_FALSE(IsKept(kNewest - 1, kNewest, {}));
  EXPECT_EQ(WhatAStartDoes(kOldest, kNewest, kSteps), "brings it up to that");
  EXPECT_EQ(WhatAStartDoes(kOldest - 1, kNewest, kSteps), "starts it cold");
}

// (kSchemaSteps's is a static_assert.)
TEST_F(MadeUpStepsTest, AGapOrAWrongEndLeadsNowhere) {
  EXPECT_TRUE(LeadTo(kSteps, kNewest));
  EXPECT_FALSE(LeadTo(kSteps, kNewest + 1));
  std::array<SchemaStep, 2> gap = kSteps;
  gap[0].from = kOldest - 1;
  EXPECT_FALSE(LeadTo(gap, kNewest));
}

// Over this build's own schema, a step like most will be: what the cache holds
// is there after it, the dirty rows, nodeids and generations among it.
TEST(SchemaStepsTest, AStepKeepsWhatTheCacheHolds) {
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection db, Database());
  ASSERT_THAT(Migrate(db, {.backing_ino = 2}), IsOk());
  ASSERT_THAT(
      db.ExecScript("INSERT INTO inodes (id, backing_ino, backing_gen, "
                    "fuse_gen) VALUES (7, 70, 1, 12345);"
                    "INSERT INTO dentries VALUES (1, x'64', 'present', 7);"
                    "INSERT INTO xattrs (inode, name, state, value) "
                    "VALUES (7, x'6b', 'present', x'76');"
                    "INSERT INTO dirty (inode, seq) VALUES (7, 9)"),
      IsOk());
  constexpr std::array<SchemaStep, 1> kStep = {
      {{.from = kSchemaVersion,
        .sql = "ALTER TABLE inodes ADD COLUMN made_up INTEGER NOT NULL "
               "DEFAULT 5"}}};
  ASSERT_THAT(TakeSchemaSteps(db, kSchemaVersion, kStep), IsOk());
  EXPECT_THAT(GetSchemaVersion(db), IsOkAndHolds(kSchemaVersion + 1));
  EXPECT_THAT(
      Rows(db, "SELECT id, fuse_gen, made_up FROM inodes ORDER BY id", 3),
      IsOkAndHolds(ElementsAre("1|0|5", "7|12345|5")));
  EXPECT_THAT(Rows(db, "SELECT inode, seq FROM dirty", 2),
              IsOkAndHolds(ElementsAre("7|9")));
  EXPECT_THAT(Rows(db, "SELECT hex(name), inode FROM dentries", 2),
              IsOkAndHolds(ElementsAre("64|7")));
  EXPECT_THAT(Rows(db, "SELECT hex(value) FROM xattrs"),
              IsOkAndHolds(ElementsAre("76")));
}

// The words of `sql` with no comment.
std::string Words(std::string_view sql) {
  std::vector<std::string_view> words;
  for (std::string_view line : absl::StrSplit(sql, '\n')) {
    line = line.substr(0, line.find("--"));
    for (std::string_view word :
         absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty())) {
      words.push_back(word);
    }
  }
  return absl::StrJoin(words, " ");
}

// The CHECKs of a table's `sql`, which no pragma tells of.
std::vector<std::string> Checks(std::string_view sql) {
  constexpr std::string_view kCheck = "CHECK (";
  std::string words = Words(sql);
  std::vector<std::string> checks;
  for (size_t at = words.find(kCheck); at != std::string::npos;
       at = words.find(kCheck, at + 1)) {
    size_t end = at + kCheck.size();
    for (int depth = 1; depth > 0 && end < words.size(); ++end) {
      if (words[end] == '(') ++depth;
      if (words[end] == ')') --depth;
    }
    checks.push_back(words.substr(at, end - at));
  }
  absl::c_sort(checks);
  return checks;
}

// What `db`'s schema is, a line for each part, whatever SQL has made it: an
// ALTER TABLE leaves another text than a CREATE TABLE.
absl::StatusOr<std::vector<std::string>> Describe(sqlite3::Connection &db) {
  std::vector<std::string> lines;
  auto add = [&](std::string_view what, std::string_view sql,
                 int columns) -> absl::Status {
    ASSIGN_OR_RETURN(std::vector<std::string> rows, Rows(db, sql, columns));
    for (const std::string &row : rows) {
      lines.push_back(absl::StrCat(what, " ", row));
    }
    return absl::OkStatus();
  };
  ASSIGN_OR_RETURN(std::vector<std::string> tables,
                   Rows(db,
                        "SELECT name FROM sqlite_schema WHERE type = 'table' "
                        "AND name NOT LIKE 'sqlite\\_%' ESCAPE '\\' "
                        "ORDER BY name"));
  for (const std::string &table : tables) {
    auto of = [&table](std::string_view pragma, std::string_view columns) {
      return absl::StrCat("SELECT ", columns, " FROM pragma_", pragma, "('",
                          table, "')");
    };
    RETURN_IF_ERROR(add("table", of("table_list", "name, wr, strict"), 3));
    RETURN_IF_ERROR(
        add(table,
            of("table_xinfo",
               "cid, name, type, \"notnull\", dflt_value, pk, hidden"),
            7));
    RETURN_IF_ERROR(add(absl::StrCat(table, " refers"),
                        of("foreign_key_list",
                           "seq, \"table\", \"from\", \"to\", on_update, "
                           "on_delete, match"),
                        7));
    RETURN_IF_ERROR(add(absl::StrCat(table, " index"),
                        of("index_list", "name, \"unique\", origin, partial"),
                        4));
    ASSIGN_OR_RETURN(
        std::vector<std::string> sql,
        Rows(db, absl::StrCat("SELECT sql FROM sqlite_schema WHERE type = "
                              "'table' AND name = '",
                              table, "'")));
    for (const std::string &check : Checks(sql.front())) {
      lines.push_back(absl::StrCat(table, " ", check));
    }
  }
  ASSIGN_OR_RETURN(std::vector<std::string> others,
                   Rows(db,
                        "SELECT sql FROM sqlite_schema WHERE type IN "
                        "('index', 'trigger') AND sql IS NOT NULL "
                        "ORDER BY type, name"));
  for (const std::string &sql : others) lines.push_back(Words(sql));
  absl::c_sort(lines);
  return lines;
}

// Describe sees each kind of change that a step may have to make.
TEST(SchemaStepsTest, ADescriptionShowsEveryPartOfASchema) {
  auto describe = [](std::string_view sql) {
    absl::StatusOr<sqlite3::Connection> db = Database();
    EXPECT_THAT(db, IsOk());
    EXPECT_THAT(db->ExecScript(sql), IsOk()) << sql;
    absl::StatusOr<std::vector<std::string>> lines = Describe(*db);
    EXPECT_THAT(lines, IsOk()) << sql;
    return lines.value_or(std::vector<std::string>{});
  };
  constexpr std::string_view kTable =
      "CREATE TABLE t (id INTEGER PRIMARY KEY, a INTEGER NOT NULL) STRICT";
  std::vector<std::string> plain = describe(kTable);
  // Another text of the same.
  EXPECT_EQ(describe("CREATE TABLE t (  -- a comment, with a CHECK (x)\n"
                     "  id INTEGER PRIMARY KEY,\n"
                     "  a INTEGER NOT NULL\n) STRICT"),
            plain);
  constexpr std::string_view kMore =
      "ALTER TABLE t ADD COLUMN b INTEGER NOT NULL DEFAULT 0";
  EXPECT_EQ(describe(absl::StrCat(kTable, ";", kMore)),
            describe("CREATE TABLE t (id INTEGER PRIMARY KEY, a INTEGER NOT "
                     "NULL, b INTEGER NOT NULL DEFAULT 0) STRICT"));
  for (std::string_view other :
       {"CREATE TABLE t (id INTEGER PRIMARY KEY, a INTEGER NOT NULL)",
        "CREATE TABLE t (id INTEGER PRIMARY KEY, a INTEGER) STRICT",
        "CREATE TABLE t (id INTEGER PRIMARY KEY, a TEXT NOT NULL) STRICT",
        "CREATE TABLE t (id INTEGER PRIMARY KEY, b INTEGER NOT NULL) STRICT",
        "CREATE TABLE t (id INTEGER PRIMARY KEY, a INTEGER NOT NULL DEFAULT 1) "
        "STRICT",
        "CREATE TABLE t (id INTEGER PRIMARY KEY, a INTEGER NOT NULL UNIQUE) "
        "STRICT",
        "CREATE TABLE t (id INTEGER PRIMARY KEY, a INTEGER NOT NULL "
        "CHECK (a IN (0, 1))) STRICT",
        "CREATE TABLE t (id INTEGER PRIMARY KEY, a INTEGER NOT NULL "
        "REFERENCES t (id)) STRICT",
        "CREATE TABLE t (id INTEGER PRIMARY KEY, a INTEGER NOT NULL) STRICT;"
        "CREATE INDEX i ON t (a)",
        "CREATE TABLE t (id INTEGER PRIMARY KEY, a INTEGER NOT NULL) STRICT;"
        "CREATE TRIGGER r AFTER DELETE ON t BEGIN SELECT 1; END"}) {
    EXPECT_NE(describe(other), plain) << other;
  }
}

constexpr std::string_view kReleased = "/test/data/released_schemas";
constexpr std::string_view kPrefix = "schema_v";

// The versions in dcfs/released_schemas. (An error, not none, if the guest has
// no such directory: its README is always there.)
absl::StatusOr<std::vector<int>> ReleasedVersions() {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(kReleased));
  std::vector<int> versions;
  for (std::string_view name : names) {
    int version = 0;
    if (absl::ConsumePrefix(&name, kPrefix) &&
        absl::ConsumeSuffix(&name, ".sql") &&
        absl::SimpleAtoi(name, &version)) {
      versions.push_back(version);
    }
  }
  absl::c_sort(versions);
  return versions;
}

// A database as the release with the schema `version` made it.
absl::StatusOr<sqlite3::Connection> ReleasedDatabase(int version) {
  ASSIGN_OR_RETURN(sqlite3::Connection db, Database());
  ASSIGN_OR_RETURN(
      std::string sql,
      ReadFileToString(absl::StrCat(kReleased, "/", kPrefix, version, ".sql")));
  RETURN_IF_ERROR(db.ExecScript(sql));
  return db;
}

// A change of schema.sql after a release needs a new version and a step.
TEST(SchemaStepsTest, TheStepsMakeThisBuildsSchemaOfEachReleasedOne) {
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection fresh, Database());
  ASSERT_THAT(fresh.ExecScript(kSchemaSql), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> expected, Describe(fresh));
  ASSERT_OK_AND_ASSIGN(std::vector<int> versions, ReleasedVersions());
  for (int version : versions) {
    SCOPED_TRACE(version);
    EXPECT_TRUE(IsKept(version, kSchemaVersion, kSchemaSteps));
    ASSERT_OK_AND_ASSIGN(sqlite3::Connection db, ReleasedDatabase(version));
    ASSERT_THAT(TakeSchemaSteps(db, version, kSchemaSteps), IsOk());
    EXPECT_THAT(Describe(db),
                IsOkAndHolds(testing::ElementsAreArray(expected)));
  }
}

// A start judges whose a released cache is as that release left it, before any
// step, and refuses another's with nothing in it changed. On NFS, over a root
// with another change time, so that it reads all that it ever does.
TEST(SchemaStepsTest, EachReleasedCacheIsJudgedThenKept) {
  ASSERT_OK_AND_ASSIGN(std::vector<int> versions, ReleasedVersions());
  for (int version : versions) {
    SCOPED_TRACE(version);
    ASSERT_OK_AND_ASSIGN(sqlite3::Connection db, ReleasedDatabase(version));
    ASSERT_THAT(
        db.ExecScript(absl::StrCat(
            "INSERT INTO cache_state (id, schema_version, source_identity, "
            "clean_shutdown) VALUES (1, ",
            version,
            ", x'02', 1);"
            "INSERT INTO inodes (id, backing_ino, backing_gen, fuse_gen, "
            "handle_type, handle, attrs_valid, ctime_s, ctime_ns) VALUES "
            "(1, 2, 0, 0, 1, x'01', 1, 1, 0), "
            "(7, 70, 0, 12345, 1, x'02', 1, 1, 0)")),
        IsOk());
    ObjectNow now = ObjectNow::kChanged;
    std::vector<uint64_t> asked;
    auto look_at =
        [&](const CachedObject &object) -> absl::StatusOr<ObjectNow> {
      asked.push_back(object.ino);
      return now;
    };
    RootIdentity root = {
        .source = {.kind = SourceIdentity::Kind::kNfs},
        .backing_ino = 2,
        .handle = {.handle_type = 1, .bytes = {1}},
        .ctime = absl::FromUnixSeconds(2),
    };
    StartFacts facts = {.boot_id = "boot", .mount_id = 1, .look_at = look_at};

    EXPECT_THAT(Migrate(db, root, facts),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         HasSubstr("another NFS server")));
    EXPECT_THAT(asked, ElementsAre(70));
    EXPECT_THAT(GetSchemaVersion(db), IsOkAndHolds(version));

    now = ObjectNow::kUnchanged;
    EXPECT_THAT(Migrate(db, root, facts), IsOk());
    EXPECT_THAT(GetSchemaVersion(db), IsOkAndHolds(kSchemaVersion));
    // So the first start forgets the owners (IdMapRestartTest).
    EXPECT_THAT(GetSourceIdMap(db), IsOkAndHolds(std::nullopt));
    EXPECT_THAT(Rows(db, "SELECT id, fuse_gen FROM inodes ORDER BY id", 2),
                IsOkAndHolds(ElementsAre("1|0", "7|12345")));
  }
}

// The commit of a release, whose version has no "-dev", has its schema among
// them; from v0.3.0 on there is one.
TEST(SchemaStepsTest, AReleasesSchemaIsKept) {
  ASSERT_OK_AND_ASSIGN(std::vector<int> versions, ReleasedVersions());
  if (!absl::EndsWith(kVersion, "-dev")) {
    EXPECT_THAT(versions, Contains(kSchemaVersion))
        << "copy dcfs/schema.sql to dcfs/released_schemas/" << kPrefix
        << kSchemaVersion << ".sql in the release's commit";
  }
  EXPECT_EQ(versions.empty(), std::string_view(kVersion) == "0.3.0-dev")
      << "no release has left its schema: dcfs/released_schemas/README.md";
}

}  // namespace
}  // namespace dcfs
