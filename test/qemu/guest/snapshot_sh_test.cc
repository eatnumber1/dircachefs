// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of guest/lib.sh's `snapshot`, by which fault_ace.sh,
// fault_freeze.sh, fault_recover.sh and sqlite_durability.sh compare two trees:
// what it does not see, they pass for the wrong reason. It goes with the last
// of them.
#include <sys/stat.h>

#include <ctime>
#include <string>
#include <string_view>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Ne;

constexpr std::string_view kScript = R"(
TESTUTIL=/test/data/testutil
. /test/data/guest/lib.sh
snapshot "$1" "$2" >"$3"
)";

class SnapshotShTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(tree_), IsOk());
    ASSERT_THAT(WriteFile(file_, "aaaa"), IsOk());
  }

  // What `snapshot` prints of the tree; `columns` is its second argument.
  absl::StatusOr<std::string> Snapshot(std::string_view columns = "") const {
    std::string printed = absl::StrCat(TestTmp(), "/printed");
    RETURN_IF_ERROR(RunCommand({"/bin/sh", "-c", std::string(kScript), "sh",
                                tree_, std::string(columns), printed}));
    return ReadFileToString(printed);
  }

  std::string tree_ = absl::StrCat(
      TestTmp(), "/",
      ::testing::UnitTest::GetInstance()->current_test_info()->name());
  std::string file_ = absl::StrCat(tree_, "/file");
};

TEST_F(SnapshotShTest, SeesAName) {
  ASSERT_OK_AND_ASSIGN(std::string before, Snapshot());
  ASSERT_THAT(Snapshot(), IsOkAndHolds(before));
  ASSERT_THAT(WriteFile(absl::StrCat(tree_, "/added")), IsOk());
  EXPECT_THAT(Snapshot(), IsOkAndHolds(Ne(before)));
}

TEST_F(SnapshotShTest, SeesContentsOfTheSameSize) {
  ASSERT_OK_AND_ASSIGN(std::string before, Snapshot());
  ASSERT_THAT(WriteFile(file_, "bbbb"), IsOk());
  EXPECT_THAT(Snapshot(), IsOkAndHolds(Ne(before)));
}

TEST_F(SnapshotShTest, SeesAMode) {
  constexpr mode_t kChanged = 0600;
  ASSERT_OK_AND_ASSIGN(std::string before, Snapshot());
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, file_, kChanged, 0), IsOk());
  EXPECT_THAT(Snapshot(), IsOkAndHolds(Ne(before)));
}

TEST_F(SnapshotShTest, SeesALinkCount) {
  ASSERT_OK_AND_ASSIGN(std::string before, Snapshot());
  ASSERT_THAT(BackingLinkat(DirFd::kCwd, file_, DirFd::kCwd,
                            absl::StrCat(TestTmp(), "/link"), 0),
              IsOk());
  EXPECT_THAT(Snapshot(), IsOkAndHolds(Ne(before)));
}

// Also with the clock behind the file's change time, as a guest's can be after
// a power cut: relatime then moves the access time at every read.
TEST_F(SnapshotShTest, MovesNoAccessTime) {
  constexpr time_t kBack = 5;
  ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(file_));
  ASSERT_THAT(RunCommand({"/bin/date", "-s",
                          absl::StrCat("@", st.st_ctim.tv_sec - kBack)}),
              IsOk());
  ASSERT_OK_AND_ASSIGN(std::string before, Snapshot("atime"));
  EXPECT_THAT(Snapshot("atime"), IsOkAndHolds(before));
  // The witness: it sees the time that another read moves.
  ASSERT_THAT(ReadFileToString(file_), IsOk());
  EXPECT_THAT(Snapshot("atime"), IsOkAndHolds(Ne(before)));
}

}  // namespace
}  // namespace dcfs
