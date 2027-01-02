// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No proof: none was tried. What is shown is when SQLite calls its hooks, and
// on which connection, and the prover has no model of SQLite.

#include "dcfs/testonly/connection_watch.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/sqlite.h"
#include "bedrock/sqlite_database.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/cost_counter.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::Gt;
using ::testing::Not;

constexpr std::string_view kSqlSum = "SELECT sum(n) FROM t";
constexpr std::string_view kSqlCount = "SELECT count(*) FROM t";
constexpr int kRows = 100;

absl::Status Ask(const sqlite3::Snapshot &cache, std::string_view sql) {
  ASSIGN_OR_RETURN(sqlite3::Statement * ask, cache.Prepared(sql));
  return ask->ForEachRow(
      [](sqlite3::Statement & /*row*/) { return absl::OkStatus(); });
}

// A Database, which writes by one connection and reads by others, each watched
// as it is opened.
class ConnectionWatchTest : public testing::Test {
 protected:
  void SetUp() override {
    sqlite3::ConnectionObserver &events = counter_;
    ASSERT_OK_AND_ASSIGN(
        sqlite3::Database opened,
        sqlite3::Database::Open(
            {.path = absl::StrCat(
                 testing::TempDir(), "/",
                 testing::UnitTest::GetInstance()->current_test_info()->name(),
                 ".db")},
            [](sqlite3::Connection &db) {
              return db.ExecScript(absl::StrCat(
                  "CREATE TABLE t (n INTEGER); WITH RECURSIVE c(n) AS (SELECT "
                  "1 UNION ALL SELECT n + 1 FROM c WHERE n < ",
                  kRows, ") INSERT INTO t SELECT n FROM c"));
            },
            [&watch = watch_, &events](sqlite3::Connection &db) {
              return watch.Watch(db, events);
            }));
    db_ = std::make_unique<sqlite3::Database>(std::move(opened));
  }

  absl::Status Read(std::string_view sql) {
    return db_->Read(
        [&](const sqlite3::Snapshot &cache) { return Ask(cache, sql); });
  }

  absl::Status Write(std::string_view sql) {
    return db_->Write(
        [&](sqlite3::Transaction &cache) { return cache.Exec(sql); });
  }

  // Before the database, whose connections use them.
  ConnectionWatch watch_;
  CostCounter counter_;
  absl_nullable std::unique_ptr<sqlite3::Database> db_;
};

TEST_F(ConnectionWatchTest, AStatementOfAReaderIsCounted) {
  ASSERT_THAT(Read(kSqlSum), IsOk());  // Opens the reader.
  counter_.Reset();
  EXPECT_THAT(Read(kSqlSum), IsOk());
  int64_t one = counter_.counts().steps;
  EXPECT_THAT(one, Gt(0));
  EXPECT_THAT(Read(kSqlSum), IsOk());
  EXPECT_EQ(counter_.counts().steps, 2 * one);
  EXPECT_EQ(counter_.counts().transactions, 0);
  // The one that writes counts in the same place.
  EXPECT_THAT(Write("INSERT INTO t VALUES (0)"), IsOk());
  EXPECT_THAT(counter_.counts().steps, Gt(2 * one));
  EXPECT_EQ(counter_.counts().transactions, 1);
}

// Of a reader that is opened while the fault is armed, and of one that was
// there before; that statement alone, and that run of it alone.
TEST_F(ConnectionWatchTest, AStatementOfAReaderFails) {
  for (std::string_view reader : {"new", "old"}) {
    SCOPED_TRACE(reader);
    FailsAStatement failure(watch_, 2, {kSqlSum});
    EXPECT_THAT(Read(kSqlSum), IsOk());
    EXPECT_THAT(Read(kSqlCount), IsOk());
    EXPECT_FALSE(failure.failed());
    EXPECT_THAT(Read(kSqlSum), Not(IsOk()));
    EXPECT_TRUE(failure.failed());
    EXPECT_THAT(Read(kSqlSum), IsOk());
  }
  EXPECT_THAT(Read(kSqlSum), IsOk());
}

TEST_F(ConnectionWatchTest, AReadersStatementsAreSeenAndItsInstructions) {
  {
    std::vector<std::string> begun;
    AtEachStatement each(watch_, [&](std::string_view sql) {
      begun.emplace_back(sql);
      return false;
    });
    EXPECT_THAT(Read(kSqlSum), IsOk());
    EXPECT_THAT(begun, Contains(kSqlSum).Times(1));
  }
  CountsInstructions all(watch_);
  EXPECT_THAT(Read(kSqlSum), IsOk());
  // Each row that it passes over is one at least.
  EXPECT_THAT(all.Take(), Gt(kRows));
  EXPECT_EQ(all.Take(), 0);
}

TEST_F(ConnectionWatchTest, SomeInstructionsAreLeftOut) {
  CountsInstructions others(watch_, "SELECT sum");
  EXPECT_THAT(Read(kSqlCount), IsOk());
  int64_t count = others.Take();
  EXPECT_THAT(count, Gt(0));
  EXPECT_THAT(Read(kSqlSum), IsOk());
  // What is left is what takes the state of the read, in both.
  EXPECT_LT(others.Take(), count);
}

TEST_F(ConnectionWatchTest, AConnectionIsWatchedOnce) {
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection db,
                       sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
  EXPECT_THAT(watch_.Watch(db, counter_), IsOk());
  EXPECT_THAT(watch_.Watch(db, counter_),
              StatusIs(absl::StatusCode::kAlreadyExists));
}

}  // namespace
}  // namespace dcfs
