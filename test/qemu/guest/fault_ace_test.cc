// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every sequence of one or two changes, with or without a persistence point
// after the first, and then a power cut (docs/design.md, "A power loss or
// kernel crash"). dcfs then serves what the backing filesystem has, and that is
// what it had at the persistence point. Cuts inside a change are
// fault_power_test.cc's.
#include <fcntl.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/crash_sequence_test.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/faulty_disks_test.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ContainerEq;
using ::testing::Not;

enum class Persistence {
  kNone,
  // dcfs's: the backing filesystem is durable, and dcfs knows it.
  kSyncPoint,
  // A syncfs(2) of the backing filesystem behind dcfs, which has its dirty rows
  // to recover then.
  kSyncfs,
};

std::string_view NameOf(Persistence point) {
  if (point == Persistence::kNone) return "";
  return point == Persistence::kSyncPoint ? "sync point, " : "syncfs, ";
}

class FaultAceTest : public CrashSequenceTest {
 protected:
  FaultAceTest() : CrashSequenceTest(DCFS_BACKING_FSTYPE) {}

  static absl::Status Persist(Persistence point) {
    if (point == Persistence::kSyncPoint) return SyncPoint();
    ASSIGN_OR_RETURN(
        FileDescriptor source,
        BackingOpenat(DirFd::kCwd, kFaultySource, O_RDONLY | O_DIRECTORY));
    return BackingSyncfs(source);
  }

  // The backing filesystem has what the sequence did up to here. It loses all
  // that it writes from now on: xfs commits its log when it likes. That is
  // first, as the snapshot's reads move access times.
  absl::StatusOr<std::vector<std::string>> DurableState() {
    RETURN_IF_ERROR(backing_disk_->DropWrites());
    return Snapshot(Backing(""));
  }

  void ExpectSequenceHolds(Operation first, Persistence point,
                           std::optional<Operation> second) {
    ASSERT_NO_FATAL_FAILURE(Begin());
    ASSERT_THAT(Apply(first), IsOk());
    std::optional<std::vector<std::string>> durable;
    if (point != Persistence::kNone) {
      ASSERT_THAT(Persist(point), IsOk());
      ASSERT_OK_AND_ASSIGN(durable, DurableState());
    }
    // It may fail: the first may have moved its file away.
    if (second.has_value()) LogIfFailed(Apply(*second), "the second");
    ASSERT_NO_FATAL_FAILURE(CutAndRestart());
    ExpectServedWithTimes();
    if (durable.has_value()) {
      ASSERT_OK_AND_ASSIGN(std::vector<std::string> after,
                           Snapshot(Backing("")));
      EXPECT_THAT(after, ContainerEq(*durable));
    }
  }

  // All nine operations on ext4, and four on the others.
  void ExpectSequencesHold(Persistence point) {
    std::vector<Operation> operations = {Operation::kCreate, Operation::kUnlink,
                                         Operation::kRename,
                                         Operation::kReplace};
    if (fstype_ == "ext4") {
      operations.assign(kOperations.begin(), kOperations.end());
    }
    for (Operation first : operations) {
      SCOPED_TRACE(absl::StrCat(NameOf(first), ", ", NameOf(point), "cut"));
      ASSERT_NO_FATAL_FAILURE(ExpectSequenceHolds(first, point, std::nullopt));
      for (Operation second : operations) {
        SCOPED_TRACE(absl::StrCat("with ", NameOf(second), " before the cut"));
        ASSERT_NO_FATAL_FAILURE(ExpectSequenceHolds(first, point, second));
      }
    }
  }
};

class FaultAceCutTest
    : public FaultAceTest,
      public testing::WithParamInterface<bedrock::NamedInput<Persistence>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FaultAceCutTest, TheSequencesHold) {
  ExpectSequencesHold(GetParam().input);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, FaultAceCutTest,
    testing::Values(
        bedrock::NamedInput<Persistence>{"ACutAfterChanges",
                                         Persistence::kNone},
        bedrock::NamedInput<Persistence>{
            "ACutAfterASyncPointKeepsWhatWasBeforeIt", Persistence::kSyncPoint},
        bedrock::NamedInput<Persistence>{"ACutAfterASyncfsKeepsWhatWasBeforeIt",
                                         Persistence::kSyncfs}),
    bedrock::CaseName());

// The witness: with no persistence point, the change is lost and that is seen.
// (That a difference between dcfs and the backing filesystem is seen is
// fault_power_test.cc's.)
TEST_F(FaultAceTest, ACutLosesAChangeThatWasNotPersisted) {
  ASSERT_NO_FATAL_FAILURE(Begin());
  ASSERT_THAT(backing_disk_->DropWrites(), IsOk());
  ASSERT_THAT(Apply(Operation::kCreate), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> with_the_change,
                       DurableState());
  ASSERT_NO_FATAL_FAILURE(CutAndRestart());
  EXPECT_THAT(Snapshot(Backing("")),
              IsOkAndHolds(Not(ContainerEq(with_the_change))));
}

}  // namespace
}  // namespace dcfs
