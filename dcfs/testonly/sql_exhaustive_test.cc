// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One test per entry of dcfs/testonly/sql_entries.cc: the function against its
// specification over every database of the derived scope, and every mutant
// found (sql_exhaustive.h); and the tests of the check itself, each of which
// makes a mistake the check must report.
#include "dcfs/testonly/sql_exhaustive.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "dcfs/context.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

// A flag no database has: the main outcome of a spec that is right only by its
// alternative.
constexpr int64_t kAnswerNobodyGives = 7;

class EntryTest : public testing::Test {
 public:
  explicit EntryTest(size_t index) : index_(index) {}

 private:
  void TestBody() override {
    const SqlEntry &entry = SqlEntries()[index_];
    SqlEntryReport report = SqlCheckEntry(entry);
    LOG(INFO) << "SQLEXH " << entry.name << " databases=" << report.databases
              << " mutants=" << report.mutants << " found=" << report.found;
    EXPECT_THAT(report.problems, IsEmpty());
  }

  size_t index_;
};

// One registered test for each entry, so that they are sharded as tests are.
const bool kRegistered = [] {
  for (size_t i = 0; i < SqlEntries().size(); ++i) {
    testing::RegisterTest(
        "SqlExhaustive", std::string(SqlEntries()[i].name).c_str(), nullptr,
        nullptr, __FILE__, __LINE__,
        [i]() -> testing::Test *absl_nonnull { return new EntryTest(i); });
  }
  return true;
}();

// A fresh entry of that name, for a test to spoil.
SqlEntry EntryOf(std::string_view name) {
  for (SqlEntry &entry : SqlMakeEntries()) {
    if (entry.name == name) {
      return std::move(entry);
    }
  }
  return SqlEntry{};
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

TEST(SqlCheck, TheSecondScopeFindsWhatTheFirstCannot) {
  // A name from another directory to an inode below needs a third inode;
  // without the second scope the mutant of the trigger that makes it unknown
  // is reported as found by no database.
  SqlEntry entry = EntryOf("ForgetBelow");
  entry.second = std::nullopt;
  EXPECT_THAT(ProblemsOf(entry), Contains(HasSubstr("inodes_delete_unknowns")));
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

TEST(SqlCheck, ReportsTwoMutantsOfOneName) {
  SqlEntry entry = EntryOf("IsDirComplete");
  entry.statements = {
      "SELECT name FROM dentries WHERE parent = ? AND state = 'absent'",
      "SELECT name FROM dentries WHERE parent = ? AND state = 'unknown'"};
  entry.vary = {"dentries.inode"};
  EXPECT_THAT(ProblemsOf(entry),
              Contains(HasSubstr("two mutants have the same name")));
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

}  // namespace
}  // namespace dcfs
