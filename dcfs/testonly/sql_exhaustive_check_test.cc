// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The tests of the check itself (sql_exhaustive.h), each of which makes a
// mistake in an entry of dcfs/testonly/sql_entries.cc that the check must
// report.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/case_name.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/invariant_rules.h"
#include "dcfs/testonly/sql_exhaustive.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::UnorderedElementsAre;
using ::testing::UnorderedElementsAreArray;

// A flag no database has: the main outcome of a spec that is right only by its
// alternative.
constexpr int64_t kAnswerNobodyGives = 7;

// A fresh entry of that name, for a test to spoil.
SqlEntry EntryOf(std::string_view name) {
  for (SqlEntry &entry : SqlMakeEntries()) {
    if (entry.name == name) {
      return std::move(entry);
    }
  }
  return SqlEntry{};
}

constexpr std::string_view kRead = "SELECT uid, gid FROM extra WHERE k = ?";

// The cell of a nullable integer column of a row.
SqlCell SqlAttribute(sqlite3::Statement &row, int column) {
  std::optional<int64_t> value = row.Column<std::optional<int64_t>>(column);
  return value.has_value() ? SqlCell(*value) : SqlCell{};
}

// What the check says of `entry`.
std::vector<std::string> ProblemsOf(const SqlEntry &entry) {
  return SqlCheckEntry(entry).problems;
}

TEST(SqlCheck, ReportsAWrongSpecification) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.spec = [](const SqlDb &db, std::span<const SqlCell>) {
    return SqlOutcome{.rows = {{int64_t{1}}}, .after = db};
  };
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
}

TEST(SqlCheck, AcceptsTheAlternativeOfAnOutcome) {
  // The outcome says one thing the function never does, an alternative what
  // it does: the baseline has nothing to report.
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.spec = [right = std::move(entry.spec)](const SqlDb &db,
                                               std::span<const SqlCell> args) {
    SqlOutcome out = right(db, args);
    SqlOutcome wrong = out;
    wrong.rows = {{kAnswerNobodyGives}};
    wrong.alternatives = {SqlAnswer{.code = out.code,
                                    .rows = std::move(out.rows),
                                    .after = std::move(out.after)}};
    return wrong;
  };
  EXPECT_THAT(ProblemsOf(entry), Not(Contains(HasSubstr("differ"))));
}

TEST(SqlCheck, ReportsAnOutcomeWhoseAlternativesAreNoneRight) {
  // The report of the difference shows the alternatives too.
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.spec = [](const SqlDb &db, std::span<const SqlCell>) {
    return SqlOutcome{.rows = {{kAnswerNobodyGives}},
                      .after = db,
                      .alternatives = {SqlAnswer{
                          .rows = {{kAnswerNobodyGives + 1}}, .after = db}}};
  };
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("; or OK (8)")));
}

// A function that takes for granted that a hold with a copy has one is asked
// only of the databases where it is so: without the precondition the check
// finds one where it is not.
TEST(SqlCheck, ThePreconditionLeavesOutTheDatabasesItIsFalseFor) {
  SqlEntry entry = EntryOf("HeldCopy");
  EXPECT_THAT(ProblemsOf(entry), IsEmpty());
  entry.precondition = nullptr;
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
}

TEST(SqlCheck, TheSecondScopeFindsWhatTheFirstCannot) {
  // The stub of another directory's name needs rows that the first scope has
  // none of; without the second the mutant of the trigger that deletes it too
  // is reported as found by no database.
  SqlEntry entry = EntryOf("ForgetSides");
  entry.second = std::nullopt;
  EXPECT_THAT(ProblemsOf(entry),
              Contains(HasSubstr("dentries_refused_deleted")));
}

TEST(SqlCheck, ReportsAReasonForAScopeThatIsSmall) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.large_scope = "no reason to";
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("take .large_scope")));
}

TEST(SqlCheck, ReportsALargeScopeWithoutItsReason) {
  SqlEntry entry = EntryOf("FindOldestDirty");
  ASSERT_FALSE(entry.large_scope.empty());
  entry.large_scope = "";
  EXPECT_THAT(ProblemsOf(entry),
              Contains(HasSubstr("an entry has without a reason")));
}

TEST(SqlCheck, ReportsAStatementThatIsNotDeclared) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.function = [right = std::move(entry.function)](
                       Context &ctx, std::span<const SqlCell> args) {
    static_cast<void>(ctx.db.Prepared("SELECT 2"));
    return right(ctx, args);
  };
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("prepares, undeclared")));
}

TEST(SqlCheck, ReportsAStatementThatIsNeverPrepared) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.statements.emplace_back("SELECT 1");
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("declares, never")));
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("no operator changes")));
}

TEST(SqlCheck, ComparesEveryTableOfThePlan) {
  // The stubs go with the names that are pruned: a specification that leaves
  // them be is wrong about a table it did not mean to be about.
  SqlEntry entry = EntryOf("PruneDentriesNotIn");
  entry.spec = [right = std::move(entry.spec)](const SqlDb &db,
                                               std::span<const SqlCell> args) {
    SqlOutcome out = right(db, args);
    out.after["subvolumes"] = db.at("subvolumes");
    return out;
  };
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
}

TEST(SqlCheck, ReportsATableThatIsNotThere) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.tables.emplace_back("nowhere");
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("not there")));
}

TEST(SqlCheck, ReportsAMutantNoDatabaseFinds) {
  SqlEntry entry = EntryOf("DeleteInode");
  entry.equivalent.clear();
  EXPECT_THAT(ProblemsOf(entry),
              Contains(HasSubstr("no database of the scope tells it")));
}

TEST(SqlCheck, ReportsAnEquivalentThatNamesNoMutant) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.equivalent = {{.mutant = "drop trigger nothing", .reason = "x"}};
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("names no mutant")));
}

TEST(SqlCheck, ReportsAnEquivalentThatTheScopeFinds) {
  SqlEntry entry = EntryOf("DeleteInode");
  entry.equivalent = {
      {.mutant = "drop trigger inodes_delete_unknowns", .reason = "it is not"}};
  EXPECT_THAT(ProblemsOf(entry),
              Contains(HasSubstr("is listed as changing nothing")));
}

TEST(SqlCheck, ReportsATableWithNoRow) {
  // No statement names the state or the inode of a name, so the name stays
  // present with no inode, which SQLite refuses.
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.statements = {"SELECT 1"};
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("has no row SQLite")));
}

TEST(SqlCheck, ReportsAValueThatStandsInNoRow) {
  // A present xattr has a value, which only a column that varies can give.
  SqlEntry entry = EntryOf("DeleteInode");
  entry.vary.clear();
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("stands in no row")));
}

// A column that takes no NULL, in a scope whose every tuple gives it NULL.
TEST(SqlCheck, ReportsAColumnThatAScopeGivesNoValue) {
  SqlEntry entry = EntryOf("GetSubvolume");
  entry.first = SqlScopeShape{.attribute_tuples = 1};
  EXPECT_THAT(ProblemsOf(entry),
              Contains(HasSubstr("subvolumes.mode has no value in the scope")));
}

// A checkpoint, which SQLite refuses inside a transaction, before the function:
// only an entry with a database of its own can run it.
TEST(SqlCheck, AnEntryWithADatabaseOfItsOwnRunsOutsideATransaction) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.function = [right = std::move(entry.function)](
                       Context &ctx, std::span<const SqlCell> args)
      -> absl::StatusOr<std::vector<SqlCells>> {
    RETURN_IF_ERROR(ctx.db.Checkpoint());
    return right(ctx, args);
  };
  EXPECT_THAT(ProblemsOf(entry), Not(IsEmpty()));
  entry.own_database = "it checkpoints";
  EXPECT_THAT(ProblemsOf(entry), IsEmpty());
}

TEST(SqlCheck, ReportsRowsOfCacheStateInASharedDatabase) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.first = SqlScopeShape{.cache_states = {SqlTuple{}}};
  EXPECT_THAT(ProblemsOf(entry),
              Contains(HasSubstr("a scope gives cache_state rows")));
}

TEST(SqlCheck, ReportsAColumnWithNoLine) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.schema = "CREATE TABLE extra (k INTEGER PRIMARY KEY, c INTEGER) STRICT";
  entry.tables.emplace_back("extra");
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("no line in the values")));
}

TEST(SqlCheck, ReportsAColumnTheSpecificationNamesThatDoesNotVary) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.spec = [right = std::move(entry.spec)](const SqlDb &db,
                                               std::span<const SqlCell> args) {
    SqlDb after = db;
    for (const SqlRow &row : SqlRowsOf(after, "directories")) {
      static_cast<void>(row.Int("epoch"));
    }
    return right(db, args);
  };
  EXPECT_THAT(ProblemsOf(entry),
              Contains(HasSubstr("directories.epoch, which does not vary")));
}

// A column the scope holds still, which no other scope varies.
TEST(SqlCheck, ReportsAColumnThatEveryScopeHoldsStill) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.spec = [right = std::move(entry.spec)](const SqlDb &db,
                                               std::span<const SqlCell> args) {
    SqlDb after = db;
    for (const SqlRow &row : SqlRowsOf(after, "directories")) {
      static_cast<void>(row.Int("epoch"));
    }
    return right(db, args);
  };
  entry.vary = {"directories.epoch"};
  entry.first = SqlScopeShape{.fixed = {"directories.epoch"}};
  EXPECT_THAT(ProblemsOf(entry),
              Contains(HasSubstr("holds directories.epoch still")));
}

// The column the specification names may be held still in one scope if
// another has it vary.
TEST(SqlCheck, AcceptsAColumnThatVariesInOneScopeOnly) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.spec = [right = std::move(entry.spec)](const SqlDb &db,
                                               std::span<const SqlCell> args) {
    SqlDb after = db;
    for (const SqlRow &row : SqlRowsOf(after, "directories")) {
      static_cast<void>(row.Int("epoch"));
    }
    return right(db, args);
  };
  entry.vary = {"directories.epoch"};
  entry.first = SqlScopeShape{.fixed = {"directories.epoch"}};
  entry.second = SqlScopeShape{};
  EXPECT_THAT(ProblemsOf(entry), Not(Contains(HasSubstr("directories.epoch"))));
}

// Two columns that no scope varies both of: a fault that needs them both would
// pass, and the report says so. It is no problem of the entry.
TEST(SqlCheck, ReportsThePairsOfColumnsThatNeverVaryTogether) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.vary = {"directories.epoch"};
  entry.first = SqlScopeShape{.fixed = {"directories.epoch"}};
  entry.second = SqlScopeShape{.fixed = {"directories.children_complete"}};
  SqlEntryReport report = SqlCheckEntry(entry);
  EXPECT_THAT(report.problems, IsEmpty());
  EXPECT_THAT(
      report.never_together,
      ElementsAre("directories.children_complete and directories.epoch"));
  entry.more_scopes.emplace_back();  // one that varies both
  EXPECT_THAT(SqlCheckEntry(entry).never_together, IsEmpty());
}

TEST(SqlCheck, ReportsTwoMutantsOfOneName) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.statements = {
      "SELECT name FROM dentries WHERE parent = ? AND state = 'absent'",
      "SELECT name FROM dentries WHERE parent = ? AND state = 'unknown'"};
  entry.vary = {"dentries.inode"};
  EXPECT_THAT(ProblemsOf(entry),
              Contains(HasSubstr("two mutants have the same name")));
}

// A text the framework prepares itself (the rules it skips a database by) is
// in the connection's cache before the function runs: a mutant of it is never
// the one prepared, and a check that did not say so would call it equivalent.
TEST(SqlCheck, ReportsAMutantThatNeverRan) {
  SqlEntry entry = EntryOf("IsDirComplete");
  static constexpr std::string_view kRules = kSqlStubRuleViolations;
  entry.tables = {"dentries", "subvolumes"};
  entry.vary = {"dentries.inode"};
  entry.statements = {kRules};
  entry.function =
      [](Context &ctx,
         std::span<const SqlCell>) -> absl::StatusOr<std::vector<SqlCells>> {
    ASSIGN_OR_RETURN(sqlite3::Statement * dump, ctx.db.Prepared(kRules));
    RETURN_IF_ERROR(dump->ForEachRow(
        [](sqlite3::Statement &) { return absl::OkStatus(); }));
    return std::vector<SqlCells>{};
  };
  entry.spec = [](const SqlDb &db, std::span<const SqlCell>) {
    return SqlOutcome{.after = db};
  };
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("the mutant never ran")));
}

// A group or a part with no target would never run, and nothing else says so:
// the targets BUILD.bazel makes (`group:part/parts`) are all the parts, from 0,
// of the groups there are, and each group has an entry.
TEST(SqlCheck, EveryPartOfAGroupHasATargetAndEveryGroupAnEntry) {
  absl::btree_map<std::string, std::vector<std::string>> targets;
  for (std::string_view target : absl::StrSplit(DCFS_SQL_TARGETS, ',')) {
    std::pair<std::string, std::string> named = absl::StrSplit(target, ':');
    targets[named.first].push_back(named.second);
  }
  std::vector<std::string_view> groups;
  for (size_t i = 0; i < kSqlGroupCount; ++i) {
    SqlGroup group = static_cast<SqlGroup>(i);
    groups.push_back(SqlGroupName(group));
    EXPECT_THAT(SqlEntries(), Contains(Field(&SqlEntry::group, Eq(group))))
        << SqlGroupName(group);
  }
  std::vector<std::string_view> with_a_target;
  with_a_target.reserve(targets.size());
  for (const auto &[group, parts] : targets) {
    with_a_target.push_back(group);
    std::vector<std::string> all;
    all.reserve(parts.size());
    for (size_t part = 0; part < parts.size(); ++part) {
      all.push_back(absl::StrCat(part, "/", parts.size()));
    }
    EXPECT_THAT(parts, UnorderedElementsAreArray(all)) << group;
  }
  EXPECT_THAT(with_a_target, UnorderedElementsAreArray(groups));
}

TEST(SqlCheck, ReportsAnEmptyScope) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.rows_max = 0;
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("scope is empty")));
}

TEST(SqlCheck, ReportsASpecificationThatNamesAColumnThatIsNotThere) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.spec = [](const SqlDb &db, std::span<const SqlCell>) {
    SqlDb after = db;
    for (const SqlRow &row : SqlRowsOf(after, "directories")) {
      row["nowhere"] = int64_t{1};
    }
    return SqlOutcome{.after = db};
  };
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("column that is not")));
}

TEST(SqlCheck, ReportsASpecificationThatReadsNullAsANumber) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.spec = [](const SqlDb &db, std::span<const SqlCell>) {
    SqlDb after = db;
    for (const SqlRow &row : SqlRowsOf(after, "dentries")) {
      static_cast<void>(row.Int("inode"));
    }
    return SqlOutcome{.after = db};
  };
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("NULL as a number")));
}

TEST(SqlCheck, ReportsAnErrorPassedForAnother) {
  // DeleteInode of no row is NotFound; a specification that says Internal
  // is told it differs.
  SqlEntry entry = EntryOf("DeleteInode");
  entry.spec = [right = std::move(entry.spec)](const SqlDb &db,
                                               std::span<const SqlCell> args) {
    SqlOutcome out = right(db, args);
    if (out.code == absl::StatusCode::kNotFound) {
      out.code = absl::StatusCode::kInternal;
    }
    return out;
  };
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
}

// The entry `name` with its function's answer put through `wrong`: a function
// that is wrong in the way the entry is for, which the check must report.
template <typename Wrong>
SqlEntry PlantedEntry(std::string_view name, Wrong spoil) {
  SqlEntry entry = EntryOf(name);
  entry.function = [right = std::move(entry.function),
                    wrong = std::move(spoil)](Context &ctx,
                                              std::span<const SqlCell> args)
      -> absl::StatusOr<std::vector<SqlCells>> {
    ASSIGN_OR_RETURN(std::vector<SqlCells> rows, right(ctx, args));
    return wrong(std::move(rows));
  };
  return entry;
}

// A listing that leaves out its first name: some database lists two.
TEST(SqlPlants, ListXattrsThatDropsAName) {
  SqlEntry entry = PlantedEntry("ListXattrs", [](std::vector<SqlCells> rows) {
    if (rows.size() > 1) {
      rows.erase(rows.begin());
    }
    return rows;
  });
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
}

// A stub that answers with another parent, and one that answers nothing.
TEST(SqlPlants, GetSubvolumeThatAnswersAnotherStub) {
  SqlEntry other_parent =
      PlantedEntry("GetSubvolume", [](const std::vector<SqlCells> &rows) {
        std::vector<SqlCells> wrong = rows;
        wrong.front().front() = std::get<int64_t>(wrong.front().front()) + 1;
        return wrong;
      });
  EXPECT_THAT(ProblemsOf(other_parent), Contains(HasSubstr("differ")));
  SqlEntry nothing = PlantedEntry(
      "GetSubvolume",
      [](const std::vector<SqlCells> &) { return std::vector<SqlCells>{}; });
  EXPECT_THAT(ProblemsOf(nothing), Contains(HasSubstr("differ")));
}

// A listing that leaves out its last entry, and one that does not resume
// after the cursor it hands out.
TEST(SqlPlants, ListDirThatLeavesOutAnEntry) {
  SqlEntry short_listing =
      PlantedEntry("ListDir", [](const std::vector<SqlCells> &rows) {
        std::vector<SqlCells> wrong = rows;
        if (!wrong.empty()) {
          wrong.pop_back();
        }
        return wrong;
      });
  EXPECT_THAT(ProblemsOf(short_listing), Contains(HasSubstr("differ")));
  SqlEntry other_cursor =
      PlantedEntry("ListDir", [](const std::vector<SqlCells> &rows) {
        std::vector<SqlCells> wrong = rows;
        for (SqlCells &entry : wrong) {
          constexpr size_t kCursor = 2;
          entry[kCursor] = std::get<int64_t>(entry[kCursor]) + 1;
        }
        return wrong;
      });
  EXPECT_THAT(ProblemsOf(other_cursor), Contains(HasSubstr("differ")));
}

// A refusal that answers another stub's id.
TEST(SqlPlants, SetRefusedThatAnswersAnotherId) {
  SqlEntry entry =
      PlantedEntry("SetRefused", [](const std::vector<SqlCells> &rows) {
        std::vector<SqlCells> wrong = rows;
        wrong.front().front() = std::get<int64_t>(wrong.front().front()) - 1;
        return wrong;
      });
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
}

class SqlPlantThatWritesNothing
    : public testing::TestWithParam<bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(SqlPlantThatWritesNothing, IsReported) {
  SqlEntry entry = EntryOf(GetParam().input);
  entry.function =
      [](Context &,
         std::span<const SqlCell>) -> absl::StatusOr<std::vector<SqlCells>> {
    return std::vector<SqlCells>{};
  };
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, SqlPlantThatWritesNothing,
    testing::Values(
        // A symlink target that is never stored: the function answers as it
        // does and writes nothing.
        bedrock::NamedInput<std::string_view>{"SetSymlinkThatWritesNothing",
                                              "SetSymlink"},
        // A stamp that is never dropped, and one never put back: only rows that
        // hold the marker (the entry's own tuples) tell the second from the
        // right one.
        bedrock::NamedInput<std::string_view>{"DropAtimeStampThatDropsNothing",
                                              "DropAtimeStamp"},
        bedrock::NamedInput<std::string_view>{
            "RestoreAtimeStampThatRestoresNothing", "RestoreAtimeStamp"},
        // An update that records nothing.
        bedrock::NamedInput<std::string_view>{"UpdateAttrThatRecordsNothing",
                                              "UpdateAttr"}),
    bedrock::CaseName());

// A touch that never writes the stamp.
TEST(SqlPlants, TouchAtimeThatNeverTouches) {
  SqlEntry entry = EntryOf("TouchAtime");
  entry.function =
      [](Context &,
         std::span<const SqlCell>) -> absl::StatusOr<std::vector<SqlCells>> {
    return std::vector<SqlCells>{{int64_t{0}}};
  };
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
}

// UpsertInode's variants (sql_entries.cc: the digits of the number in base
// three are the probe's generation, handle and birth time, and a reply, which
// here is the one of the row's own times), cut to a few so that a plant is
// small.
constexpr int64_t kSameReply = 81 + 243;
constexpr int64_t kGenerationStep = 1;
constexpr int64_t kHandleStep = 3;
constexpr int64_t kBirthStep = 9;
constexpr int64_t kDigits = 3;
constexpr int64_t kStaleShift = 1000;

// What the function asked is taken wrong: the digit of the variant at `step`
// as zero (a digit of the probe's identity left out), or, where `step` is
// zero, the inode number moved by kStaleShift.
struct Spoil {
  int64_t step;
};

void Spoiled(const Spoil &how, std::vector<SqlCell> &args) {
  if (how.step == 0) {
    args[0] = std::get<int64_t>(args[0]) + kStaleShift;
    return;
  }
  int64_t variant = std::get<int64_t>(args[1]);
  args[1] = variant - (((variant / how.step) % kDigits) * how.step);
}

// The entry with the function asked of the arguments `how` spoils, and only
// the variants of the scope that it names.
SqlEntry UpsertThatTakes(std::vector<int64_t> variants, Spoil how) {
  SqlEntry entry = EntryOf("UpsertInode");
  entry.second.reset();
  entry.limits = std::move(variants);
  entry.function = [right = std::move(entry.function), how](
                       Context &ctx, std::span<const SqlCell> args) {
    std::vector<SqlCell> wrong(args.begin(), args.end());
    Spoiled(how, wrong);
    return right(ctx, wrong);
  };
  return entry;
}

// The ways of a wrong match: another generation taken for the same object,
// a handle of another type or length, a birth time that disagrees, and a stale
// row (one of the number a new object takes) left standing.
TEST(SqlPlants, UpsertInodeThatMatchesTheWrongRow) {
  EXPECT_THAT(ProblemsOf(UpsertThatTakes({kSameReply + kGenerationStep},
                                         {.step = kGenerationStep})),
              Contains(HasSubstr("differ")));
  EXPECT_THAT(ProblemsOf(UpsertThatTakes(
                  {kSameReply + kHandleStep, kSameReply + (2 * kHandleStep)},
                  {.step = kHandleStep})),
              Contains(HasSubstr("differ")));
  EXPECT_THAT(ProblemsOf(UpsertThatTakes(
                  {kSameReply + kBirthStep, kSameReply + (2 * kBirthStep)},
                  {.step = kBirthStep})),
              Contains(HasSubstr("differ")));
  EXPECT_THAT(ProblemsOf(UpsertThatTakes({kSameReply}, {.step = 0})),
              Contains(HasSubstr("differ")));
}

// UpsertInode's flag for a removed record: its third argument.
constexpr size_t kRemovedRecordArgument = 2;

// The removed record is not looked at: the object it holds gets a second row
// and nodeid.
TEST(SqlPlants, UpsertInodeThatForgetsTheRemovedRecord) {
  SqlEntry entry = EntryOf("UpsertInode");
  entry.first = std::move(entry.more_scopes.front());
  entry.more_scopes.clear();
  entry.second.reset();
  entry.function = [right = std::move(entry.function)](
                       Context &ctx, std::span<const SqlCell> args) {
    std::vector<SqlCell> wrong(args.begin(), args.end());
    wrong.at(kRemovedRecordArgument) = int64_t{0};
    return right(ctx, wrong);
  };
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
}

// A record that is whole whatever the set.
TEST(SqlPlants, XattrsRecordedWholeThatSaysYes) {
  SqlEntry entry =
      PlantedEntry("XattrsRecordedWhole", [](const std::vector<SqlCells> &) {
        return std::vector<SqlCells>{{int64_t{1}}};
      });
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
}

// A list of the held mounts that is not in order: reversed.
TEST(SqlPlants, ListHeldMountsThatIsReversed) {
  SqlEntry entry =
      PlantedEntry("ListHeldMounts", [](std::vector<SqlCells> rows) {
        return std::vector<SqlCells>{rows.rbegin(), rows.rend()};
      });
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
}

// The attribute columns of a row take values of their own, together: a
// function that reads uid for gid is told from one that does not (with the
// same number in both, and no NULL to tell them, it is not).
TEST(SqlCheck, ASwapOfTwoAttributeColumnsIsSeen) {
  SqlEntry entry = {
      .name = "swap",
      .tables = {"extra"},
      .statements = {kRead},
      .arguments = "i",
      .function = [](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        ASSIGN_OR_RETURN(sqlite3::Statement * read, ctx.db.Prepared(kRead));
        RETURN_IF_ERROR(read->Bind(1, std::get<int64_t>(args[0])));
        std::vector<SqlCells> rows;
        RETURN_IF_ERROR(read->ForEachRow([&](sqlite3::Statement &row) {
          // gid, uid: the columns the wrong way round.
          rows.push_back({SqlAttribute(row, 1), SqlAttribute(row, 0)});
          return absl::OkStatus();
        }));
        return rows;
      },
      .spec =
          [](const SqlDb &db, std::span<const SqlCell> args) {
            SqlOutcome out{.after = db};
            for (const SqlRow &row : SqlRowsOf(out.after, "extra")) {
              if (row.Int("k") == std::get<int64_t>(args[0])) {
                out.rows.push_back({row["uid"], row["gid"]});
              }
            }
            return out;
          },
      .schema =
          "CREATE TABLE extra (k INTEGER PRIMARY KEY, uid INTEGER NOT "
          "NULL, gid INTEGER NOT NULL) STRICT"};
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
}

// An entry over a table of its own (extra) that runs `sql` with the key bound
// and does `effect` to the rows of it, as its specification.
SqlEntry ExtraEntry(std::string_view sql,
                    absl::AnyInvocable<void(SqlDb &, int64_t) const> change) {
  // The function: the statement with the key bound.
  SqlFunction function = [sql](Context &ctx, std::span<const SqlCell> args)
      -> absl::StatusOr<std::vector<SqlCells>> {
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt, ctx.db.Prepared(sql));
    RETURN_IF_ERROR(stmt->Bind(1, std::get<int64_t>(args[0])));
    RETURN_IF_ERROR(stmt->ExecuteOnce());
    return std::vector<SqlCells>{};
  };
  return SqlEntry{
      .name = "extra",
      .tables = {"extra"},
      .statements = {sql},
      .arguments = "i",
      .function = std::move(function),
      .spec =
          [effect = std::move(change)](const SqlDb &db,
                                       std::span<const SqlCell> args) {
            SqlOutcome out{.after = db};
            effect(out.after, std::get<int64_t>(args[0]));
            return out;
          },
      .schema =
          "CREATE TABLE extra (k INTEGER PRIMARY KEY, uid INTEGER, gid "
          "INTEGER) STRICT"};
}

// The upsert sets uid to 1 and gid to 2 of the row of the key, or makes it.
void SetBoth(SqlDb &db, int64_t key) {
  bool found = false;
  for (const SqlRow &row : SqlRowsOf(db, "extra")) {
    if (row.Int("k") == key) {
      found = true;
      row["uid"] = int64_t{1};
      row["gid"] = int64_t{2};
    }
  }
  if (!found) {
    db.at("extra").rows.push_back({key, int64_t{1}, int64_t{2}});
  }
}

constexpr int64_t kAddedUid = 5;

// The upsert makes the row, or leaves it as it is.
void AddOnce(SqlDb &db, int64_t key) {
  bool found = SqlCount(db, "extra", [&](const SqlRow &row) {
                 return row.Int("k") == key;
               }) > 0;
  if (!found) {
    db.at("extra").rows.push_back({key, kAddedUid, SqlCell{}});
  }
}

// An upsert's SET and its ON CONFLICT clause are logic, which the check
// changes: each SET term dropped, and the clause itself (a plain INSERT, which
// fails on a row there).
TEST(SqlCheck, AnUpsertsSetTermsAndConflictClauseAreMutated) {
  SqlEntry entry = ExtraEntry(
      "INSERT INTO extra (k, uid, gid) VALUES (?1, 1, 2) ON CONFLICT (k) DO "
      "UPDATE SET uid = excluded.uid, gid = excluded.gid",
      SetBoth);
  SqlEntryReport report = SqlCheckEntry(entry);
  EXPECT_THAT(report.problems, IsEmpty());
  EXPECT_EQ(report.mutants, 5);
  EXPECT_EQ(report.found, 5);
}

// The problems of an entry whose function adds nothing for the key `fault`,
// as the specification says it does: the check finds the fault only if
// `arguments` ever gives that key. The scope has two ids, kFirstId and
// kSecondId.
std::vector<std::string> ProblemsOfFaultAt(std::string_view arguments,
                                           int64_t fault) {
  SqlEntry entry = ExtraEntry(
      "INSERT OR IGNORE INTO extra (k, uid) VALUES (?1, 5)", AddOnce);
  entry.arguments = arguments;
  entry.function = [real = std::move(entry.function), fault](
                       Context &ctx, std::span<const SqlCell> args)
      -> absl::StatusOr<std::vector<SqlCells>> {
    if (std::get<int64_t>(args[0]) == fault) return std::vector<SqlCells>{};
    return real(ctx, args);
  };
  return ProblemsOf(entry);
}

constexpr int64_t kFirstId = 2;  // the scope's ids, as sql_exhaustive.cc has
constexpr int64_t kSecondId = (int64_t{1} << 32) + 2;

// A position ('p') is below every id, each id, and above all of them; 'q' is
// the one above all. An argument kind that tried less would leave the faults
// at those keys unseen in every entry that uses it.
TEST(SqlCheck, APositionTriesBelowEachAndAboveEveryId) {
  for (int64_t fault : {int64_t{0}, kFirstId, kSecondId, kSecondId + 1}) {
    EXPECT_THAT(ProblemsOfFaultAt("p", fault), Contains(HasSubstr("differ")))
        << fault;
  }
  // The control: an id is never below or above them all.
  EXPECT_THAT(ProblemsOfFaultAt("i", 0), IsEmpty());
  EXPECT_THAT(ProblemsOfFaultAt("i", kSecondId + 1), IsEmpty());
}

TEST(SqlCheck, TheTopPositionTriesOnlyAboveEveryId) {
  EXPECT_THAT(ProblemsOfFaultAt("q", kSecondId + 1),
              Contains(HasSubstr("differ")));
  for (int64_t fault : {int64_t{0}, kFirstId, kSecondId}) {
    EXPECT_THAT(ProblemsOfFaultAt("q", fault),
                Not(Contains(HasSubstr("differ"))))
        << fault;
  }
}

// A letter that names no argument kind stops the run: it would otherwise mean
// 'b', and an entry would be checked over arguments it never asked for.
TEST(SqlCheck, AnArgumentKindThatIsNoneOfThemStopsTheRun) {
  SqlEntry entry = ExtraEntry(
      "INSERT OR IGNORE INTO extra (k, uid) VALUES (?1, 5)", AddOnce);
  entry.arguments = "z";
  // gtest's EXPECT_DEATH expands to an unbraced if.
  // NOLINTNEXTLINE(readability-inconsistent-ifelse-braces)
  EXPECT_DEATH(SqlCheckEntry(entry), "none of them: z");
}

// An entry checked in parts: each part runs its share of the mutants, and the
// parts together run every mutant once, found or listed.
TEST(SqlCheck, ThePartsOfAnEntryRunEveryMutantOnce) {
  constexpr size_t kParts = 3;
  int found = 0;
  absl::btree_multiset<std::string> ran;
  for (size_t index = 0; index < kParts; ++index) {
    SqlEntry entry = ExtraEntry(
        "INSERT INTO extra (k, uid, gid) VALUES (?1, 1, 2) ON CONFLICT (k) DO "
        "UPDATE SET uid = excluded.uid, gid = excluded.gid",
        SetBoth);
    SqlEntryReport report =
        SqlCheckEntry(entry, SqlPart{.index = index, .count = kParts});
    EXPECT_THAT(report.problems, IsEmpty());
    EXPECT_EQ(report.mutants_total, 5);
    ran.insert(report.ran.begin(), report.ran.end());
    found += report.found;
  }
  // Five different mutants, each once (not one twice and another not at all).
  EXPECT_EQ(ran.size(), 5);
  EXPECT_EQ(absl::btree_set<std::string>(ran.begin(), ran.end()).size(), 5);
  EXPECT_EQ(found, 5);
}

// The parts of the check of `entry`, in order.
std::vector<SqlEntryReport> PartsOf(const SqlEntry &entry, size_t count) {
  std::vector<SqlEntryReport> reports;
  reports.reserve(count);
  for (size_t index = 0; index < count; ++index) {
    reports.push_back(
        SqlCheckEntry(entry, SqlPart{.index = index, .count = count}));
  }
  return reports;
}

// A function that is wrong is reported by part 0, the one that checks it.
TEST(SqlCheck, PartZeroAloneChecksTheFunctionItself) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.function = [right = std::move(entry.function)](
                       Context &ctx, std::span<const SqlCell> args)
      -> absl::StatusOr<std::vector<SqlCells>> {
    ASSIGN_OR_RETURN(std::vector<SqlCells> rows, right(ctx, args));
    rows.push_back({kAnswerNobodyGives});
    return rows;
  };
  std::vector<SqlEntryReport> parts = PartsOf(entry, 2);
  EXPECT_THAT(parts[0].problems, Contains(HasSubstr("differ")));
  EXPECT_GT(parts[0].databases, 0);
  EXPECT_EQ(parts[1].databases, 0);
}

constexpr std::string_view kSetUid = "UPDATE extra SET uid = 1 WHERE k = ?1";
constexpr std::string_view kSetGid = "UPDATE extra SET gid = 2 WHERE k = ?1";

// Its second statement is prepared only where the first changed a row: not on
// the first database of the scope, which is empty.
SqlEntry LateStatementEntry() {
  SqlEntry entry = ExtraEntry(kSetUid, [](SqlDb &db, int64_t key) {
    for (const SqlRow &row : SqlRowsOf(db, "extra")) {
      if (row.Int("k") == key) {
        row["uid"] = int64_t{1};
        row["gid"] = int64_t{2};
      }
    }
  });
  entry.statements.emplace_back(kSetGid);
  entry.function = [](Context &ctx, std::span<const SqlCell> args)
      -> absl::StatusOr<std::vector<SqlCells>> {
    for (std::string_view sql : {kSetUid, kSetGid}) {
      ASSIGN_OR_RETURN(sqlite3::Statement * stmt, ctx.db.Prepared(sql));
      RETURN_IF_ERROR(stmt->Bind(1, std::get<int64_t>(args[0])));
      RETURN_IF_ERROR(stmt->ExecuteOnce());
      if (ctx.db.Changes() == 0) {
        break;
      }
    }
    return std::vector<SqlCells>{};
  };
  return entry;
}

// A mutant of a statement that only a later database has the function prepare
// is run there, in a part that does not check the function too.
TEST(SqlCheck, AMutantOfALatePreparedStatementIsRun) {
  constexpr size_t kParts = 2;
  std::vector<std::string> mutants;
  int found = 0;
  for (const SqlEntryReport &part : PartsOf(LateStatementEntry(), kParts)) {
    EXPECT_THAT(part.problems, IsEmpty());
    mutants.insert(mutants.end(), part.ran.begin(), part.ran.end());
    found += part.found;
  }
  EXPECT_EQ(static_cast<size_t>(found), mutants.size());
  // Two listed ones, so that each part has one: that it is found is said.
  std::vector<std::string> late;
  for (const std::string &name : mutants) {
    if (absl::StrContains(name, "gid")) {
      late.push_back(name);
    }
  }
  ASSERT_GE(late.size(), kParts);
  SqlEntry entry = LateStatementEntry();
  for (size_t i = 0; i < kParts; ++i) {
    entry.equivalent.push_back({.mutant = late[i], .reason = "it is not"});
  }
  for (const SqlEntryReport &part : PartsOf(entry, kParts)) {
    EXPECT_THAT(part.problems,
                Contains(HasSubstr("is listed as changing nothing")));
  }
}

// A function that prepares nothing has no mutant run: each part says so.
TEST(SqlCheck, ReportsAFunctionThatPreparesNothing) {
  SqlEntry entry = LateStatementEntry();
  entry.function =
      [](Context &,
         std::span<const SqlCell>) -> absl::StatusOr<std::vector<SqlCells>> {
    return std::vector<SqlCells>{};
  };
  for (const SqlEntryReport &part : PartsOf(entry, 2)) {
    EXPECT_THAT(part.problems, Contains(HasSubstr("prepares nothing")));
    EXPECT_THAT(part.problems, Contains(HasSubstr("the mutant never ran")));
  }
}

// What a specification asked of a database that it does not hold goes to a
// list the whole process shares (SqlSpecProblems); a test that leaves some
// there would fail the next one. So each test ends with the list empty, or
// fails itself.
class NothingLeftBehind : public testing::EmptyTestEventListener {
 public:
  void OnTestEnd(const testing::TestInfo &) override {
    std::vector<std::string> &problems = SqlSpecProblems();
    if (!problems.empty()) {
      ADD_FAILURE() << problems.size() << " specification problems left in "
                    << "SqlSpecProblems(), the first: " << problems.front();
      problems.clear();
    }
  }
};

// gtest owns the listener.
const bool kListening = [] {
  testing::UnitTest::GetInstance()->listeners().Append(new NothingLeftBehind);
  return true;
}();

// A 'w' argument that is not a list of id:set pairs of a set there is stops
// the run: it would read as nobody keeping the inode, in the function and in
// the specification alike. (The empty text is legal: nobody keeps anything.)
SqlOutcome SpecifyKept(std::string_view kept) {
  SqlEntry entry = EntryOf("FindOldestDirty");
  SqlDb db;
  db["dirty"];  // a table with no row
  std::vector<SqlCell> args = {int64_t{0}, std::string(kept)};
  return entry.spec(db, args);
}

TEST(SqlCheck, AKeepersArgumentThatIsNotPairsOfIdAndSetStopsTheRun) {
  // gtest's EXPECT_DEATH expands to an unbraced if.
  // NOLINTBEGIN(readability-inconsistent-ifelse-braces)
  EXPECT_DEATH(SpecifyKept("1:x"), "not id:set");
  EXPECT_DEATH(SpecifyKept("1:0:2"), "not id:set");
  EXPECT_DEATH(SpecifyKept("1:0,,2:1"), "not id:set");
  EXPECT_DEATH(SpecifyKept("1:0,"), "not id:set");
  EXPECT_DEATH(SpecifyKept("1:7"), "set there is not");
  EXPECT_DEATH(SpecifyKept("1:-1"), "set there is not");
  // NOLINTEND(readability-inconsistent-ifelse-braces)
  for (std::string_view legal : {"", "1:0,2:2"}) {
    SqlOutcome outcome = SpecifyKept(legal);
    EXPECT_THAT(SqlSpecProblems(), IsEmpty());
    EXPECT_THAT(outcome.rows, ElementsAre(ElementsAre(int64_t{0}, int64_t{0})));
  }
}

// A part that is no part of the count leaves mutants that no part runs: red.
TEST(SqlCheck, APartOutsideTheCountIsReported) {
  SqlEntry entry = EntryOf("IsDirComplete");
  EXPECT_THAT(SqlCheckEntry(entry, SqlPart{.index = 2, .count = 2}).problems,
              Contains(HasSubstr("is no part")));
  EXPECT_THAT(SqlCheckEntry(entry, SqlPart{.index = 0, .count = 0}).problems,
              Contains(HasSubstr("is no part")));
}

// An INSERT OR IGNORE is logic, too: without the clause a row there is an
// error.
TEST(SqlCheck, AnInsertOrIgnoreIsMutated) {
  SqlEntry entry = ExtraEntry(
      "INSERT OR IGNORE INTO extra (k, uid) VALUES (?1, 5)", AddOnce);
  SqlEntryReport report = SqlCheckEntry(entry);
  EXPECT_THAT(report.problems, IsEmpty());
  EXPECT_EQ(report.mutants, 2);
}

// A held mount that is not added.
TEST(SqlPlants, AddHeldMountThatAddsNothing) {
  SqlEntry entry = EntryOf("AddHeldMount");
  entry.function =
      [](Context &,
         std::span<const SqlCell>) -> absl::StatusOr<std::vector<SqlCells>> {
    return std::vector<SqlCells>{};
  };
  entry.statements.clear();
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
}

// An argument 'n' is one name, each of the scope's once (a 'k' is a set of
// them, the empty one included).
TEST(SqlCheck, AnArgumentNIsOneNameEachOfTheScopes) {
  auto seen = std::make_shared<absl::btree_set<std::string>>();
  SqlEntry entry = {
      .name = "names",
      .tables = {"extra"},
      .statements = {kRead},
      .arguments = "in",
      .function = [seen](Context &ctx, std::span<const SqlCell> args)
          -> absl::StatusOr<std::vector<SqlCells>> {
        seen->insert(std::get<std::string>(args[1]));
        ASSIGN_OR_RETURN(sqlite3::Statement * read, ctx.db.Prepared(kRead));
        RETURN_IF_ERROR(read->Bind(1, std::get<int64_t>(args[0])));
        RETURN_IF_ERROR(read->ForEachRow(
            [](sqlite3::Statement &) { return absl::OkStatus(); }));
        return std::vector<SqlCells>{};
      },
      .spec = [](const SqlDb &db,
                 std::span<const SqlCell>) { return SqlOutcome{.after = db}; },
      .schema =
          "CREATE TABLE extra (k INTEGER PRIMARY KEY, uid INTEGER NOT "
          "NULL, gid INTEGER NOT NULL) STRICT"};
  static_cast<void>(ProblemsOf(entry));
  EXPECT_THAT(*seen, UnorderedElementsAre("a", "b"));
}

// A write of an xattr that writes nothing: each entry of the xattr writes is
// red for it.
TEST(SqlPlants, AnXattrWriteThatWritesNothing) {
  for (std::string_view name :
       {"CachedSetXattr", "CachedRemoveXattr", "ForgetXattr",
        "MarkXattrsUnknown", "ReplaceXattrs", "FillXattr", "FillXattrAbsent"}) {
    SCOPED_TRACE(name);
    SqlEntry entry = EntryOf(name);
    entry.function =
        [](Context &,
           std::span<const SqlCell>) -> absl::StatusOr<std::vector<SqlCells>> {
      return std::vector<SqlCells>{};
    };
    EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
  }
}

// A row of the backing inode number that is never found.
TEST(SqlPlants, RowOfBackingObjectThatFindsNone) {
  SqlEntry entry = PlantedEntry(
      "RowOfBackingObject",
      [](const std::vector<SqlCells> &) { return std::vector<SqlCells>{}; });
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
}

// A write of a name or a listing's record that writes nothing: each entry of
// the names that writes is red for it.
TEST(SqlPlants, ANameWriteThatWritesNothing) {
  for (std::string_view name :
       {"LinkDentry", "SetNegative", "MarkUnknown", "MarkDirComplete",
        "MarkDirIncomplete", "ForgetNegativeDentries",
        "ForgetPositiveDentries"}) {
    SCOPED_TRACE(name);
    SqlEntry entry = EntryOf(name);
    entry.function =
        [](Context &,
           std::span<const SqlCell>) -> absl::StatusOr<std::vector<SqlCells>> {
      return std::vector<SqlCells>{};
    };
    EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
  }
}

// A lookup that knows nothing of the name, and a parent that is never known.
TEST(SqlPlants, ALookupThatKnowsNothingAndAParentNeverKnown) {
  SqlEntry lookup =
      PlantedEntry("CachedLookup", [](const std::vector<SqlCells> &) {
        return std::vector<SqlCells>{
            {static_cast<int64_t>(LookupResult::Kind::kUnknown), int64_t{0}}};
      });
  EXPECT_THAT(ProblemsOf(lookup), Contains(HasSubstr("differ")));
  SqlEntry parent = PlantedEntry(
      "CachedParentOf",
      [](const std::vector<SqlCells> &) { return std::vector<SqlCells>{}; });
  EXPECT_THAT(ProblemsOf(parent), Contains(HasSubstr("differ")));
}

// A mark that marks nothing: each entry of the marks that writes is red for
// it.
TEST(SqlPlants, AMarkThatMarksNothing) {
  for (std::string_view name :
       {"MarkAtimeRow", "MarkUnseenStore", "MarkDirty", "MarkSyncFailed",
        "MarkDirectoriesFailed", "MarkWrittenHeld", "MarkHeld", "HoldInode"}) {
    SCOPED_TRACE(name);
    SqlEntry entry = EntryOf(name);
    entry.function =
        [](Context &,
           std::span<const SqlCell>) -> absl::StatusOr<std::vector<SqlCells>> {
      return std::vector<SqlCells>{};
    };
    EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("differ")));
  }
}

// A count that is always zero, and a copy that is never there.
TEST(SqlPlants, ACountOfZeroAndACopyNeverThere) {
  SqlEntry count =
      PlantedEntry("CountDirtyRows", [](const std::vector<SqlCells> &) {
        return std::vector<SqlCells>{{int64_t{0}}};
      });
  EXPECT_THAT(ProblemsOf(count), Contains(HasSubstr("differ")));
  SqlEntry copy = PlantedEntry("HeldCopy", [](const std::vector<SqlCells> &) {
    return std::vector<SqlCells>{};
  });
  EXPECT_THAT(ProblemsOf(copy), Contains(HasSubstr("differ")));
}

}  // namespace
}  // namespace dcfs
