// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/golden.h"

#include <string>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

// Alpine's 6.12, which predates the change the predicate names, and the
// pinned kernel's 6.18 (dcfs/backing_filesystem_test.cc has the others).
constexpr char kBefore[] = "6.12.114-0-virt";
constexpr char kAfter[] = "6.18.58-0-virt";

TEST(ExpandGoldenTest, LinesComeThroughWithoutBlanksAndComments) {
  EXPECT_THAT(ExpandGolden("# why\nopenat(backing)\n\nread(backing)\n", kAfter),
              IsOkAndHolds("openat(backing)\nread(backing)\n"));
}

TEST(ExpandGoldenTest, AnUnlessLineIsKeptOnlyWhereThePredicateFails) {
  constexpr char kGolden[] =
      "syncfs(backing)\n"
      "unless SyncfsReportsStoppedExt4: fsync(backing)\n"
      "fstatfs(backing)\n";
  EXPECT_THAT(ExpandGolden(kGolden, kBefore),
              IsOkAndHolds("syncfs(backing)\nfsync(backing)\n"
                           "fstatfs(backing)\n"));
  EXPECT_THAT(ExpandGolden(kGolden, kAfter),
              IsOkAndHolds("syncfs(backing)\nfstatfs(backing)\n"));
}

TEST(ExpandGoldenTest, AnUnknownPredicateOrAMissingLineIsAnError) {
  EXPECT_THAT(ExpandGolden("unless IsTuesday: fsync(backing)\n", kAfter),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ExpandGolden("unless SyncfsReportsStoppedExt4\n", kAfter),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ExpandGolden("unless SyncfsReportsStoppedExt4: \n", kAfter),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// The checked-in golden of the sync point, which guest/syscall_traces.sh
// compares with the daemon's backing syscalls: for an ext4 source, the fsync
// of the source's root follows the syncfs before 6.13 only.
TEST(ExpandGoldenTest, TheSyncPointGoldenHasTheFsyncBeforeLinux6Point13Only) {
  ASSERT_OK_AND_ASSIGN(std::string golden,
                       ReadFileToString("/test/data/guest/sync_point.golden"));
  EXPECT_THAT(
      ExpandGolden(golden, kBefore),
      IsOkAndHolds("fstatfs(backing)\nsyncfs(backing)\nfstatfs(backing)\n"
                   "fsync(backing)\nfstatfs(backing)\n"));
  EXPECT_THAT(
      ExpandGolden(golden, kAfter),
      IsOkAndHolds("fstatfs(backing)\nsyncfs(backing)\nfstatfs(backing)\n"
                   "fstatfs(backing)\n"));
}

// The budget rows of the sync point are those of the expansion it has: the one
// with the fsync of the root has the 6.12 ext4 call counts (5 backing, 3
// syncs).
TEST(BudgetOpOfGoldenTest, TheFsyncOfTheRootSelectsItsOwnRows) {
  ASSERT_OK_AND_ASSIGN(std::string golden,
                       ReadFileToString("/test/data/guest/sync_point.golden"));
  ASSERT_OK_AND_ASSIGN(std::string before, ExpandGolden(golden, kBefore));
  ASSERT_OK_AND_ASSIGN(std::string after, ExpandGolden(golden, kAfter));
  EXPECT_EQ(BudgetOpOfGolden(before, "sync-point"), "sync-point-root-fsync");
  EXPECT_EQ(BudgetOpOfGolden(after, "sync-point"), "sync-point");
  EXPECT_EQ(BudgetOpOfGolden("", "sync-point"), "sync-point");
}

}  // namespace
}  // namespace dcfs
