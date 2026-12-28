// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/cache_rows.h"

#include <string>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Not;

TEST(CountInCacheTest, AStatementThatWritesIsRefused) {
  std::string path = absl::StrCat(testing::TempDir(), "/refused.db");
  ASSERT_THAT(ExecOnCache(path, "CREATE TABLE kept (row INTEGER)"), IsOk());
  ASSERT_THAT(ExecOnCache(path, "INSERT INTO kept VALUES (7)"), IsOk());
  EXPECT_THAT(CountInCache(path, "DELETE FROM kept"), Not(IsOk()));
  EXPECT_THAT(CountInCache(path, "SELECT row FROM kept"), IsOkAndHolds(7));
}

// A daemon shuts every other program out of its cache, and what it has
// committed is in the log, not in the database, until a checkpoint.
TEST(CountInCacheTest, ADaemonsCommittedRowsAreCounted) {
  std::string path = absl::StrCat(testing::TempDir(), "/held.db");
  sqlite3::ConnectionFactory factory = {.path = path, .only_user = true};
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection daemon, factory.Open());
  ASSERT_THAT(daemon.Exec("CREATE TABLE kept (row INTEGER)"), IsOk());
  ASSERT_THAT(daemon.Exec("INSERT INTO kept VALUES (7)"), IsOk());
  EXPECT_THAT(CountInCache(path, "SELECT row FROM kept"), IsOkAndHolds(7));
  // The look changed nothing for the daemon.
  ASSERT_THAT(daemon.Exec("INSERT INTO kept VALUES (8)"), IsOk());
  EXPECT_THAT(CountInCache(path, "SELECT count(*) FROM kept"), IsOkAndHolds(2));
}

}  // namespace
}  // namespace dcfs
