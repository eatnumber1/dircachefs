// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The xfstests runner (test/qemu/guest/xfstests.h) with a program in the place
// of xfstests' `check` (fake_xfstests_check_main.cc).
#include "test/qemu/guest/xfstests.h"

#include <fcntl.h>
#include <sys/stat.h>  // IWYU pragma: keep (S_IFIFO)
#include <sys/types.h>
#include <unistd.h>

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/xfstests_lists.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// The macro is <sys/stat.h>'s, which the check does not find.
// NOLINTNEXTLINE(misc-include-cleaner): included above
constexpr mode_t kOwnersFifo = S_IFIFO | 0600;

auto Result(std::string_view id, XfstestsOutcome outcome,
            const testing::Matcher<std::string> &detail = IsEmpty()) {
  return AllOf(Field(&XfstestsResult::id, id),
               Field(&XfstestsResult::outcome, outcome),
               Field(&XfstestsResult::detail, detail));
}

TEST(XfstestsLocalConfigTest, SplitsTheTypeOfAFuseFileSystem) {
  EXPECT_EQ(XfstestsLocalConfig({.type = "fuse.loopback",
                                 .test = {"/b/test/fs", "/mnt/test"},
                                 .scratch = {"/b/scratch/fs", "/mnt/scratch"}}),
            "export FSTYP=fuse\nexport FUSE_SUBTYP=.loopback\n"
            "export TEST_DEV=/b/test/fs\nexport TEST_DIR=/mnt/test\n"
            "export SCRATCH_DEV=/b/scratch/fs\n"
            "export SCRATCH_MNT=/mnt/scratch\n");
  EXPECT_THAT(XfstestsLocalConfig({.type = "ext4",
                                   .test = {"/dev/vda", "/mnt/test"},
                                   .scratch = {"/dev/vdb", "/mnt/scratch"}}),
              testing::StartsWith("export FSTYP=ext4\nexport TEST_DEV="));
}

// Tests are named by their paths in the suite, so they run there.
TEST(XfstestsInImageTest, EntersTheImageAndItsOwnIpcNamespace) {
  XfstestsSuite suite = XfstestsInImage(
      "/image",
      {.type = "ext4",
       .test = {.source = "/dev/vda", .directory = "/mnt/test"},
       .scratch = {.source = "/dev/vdb", .directory = "/mnt/scratch"}});
  EXPECT_EQ(suite.directory, "/image/xfstests");
  EXPECT_EQ(suite.scratch, "/image/mnt/scratch");
  EXPECT_THAT(
      suite.check,
      ElementsAre("/bin/chroot", "/image", "/usr/bin/env", "-C", "/xfstests",
                  "PATH=/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin",
                  "HOME=/root", "src/nsexec", "-i", "-z", "bash", "./check"));
}

class RunXfstestsTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string tmp = TestEnvironmentValue("TEST_TMPDIR");
    suite_ = {.directory = absl::StrCat(tmp, "/suite"),
              .check = {absl::StrCat(TestEnvironmentValue("TEST_SRCDIR"), "/",
                                     TestEnvironmentValue("TEST_WORKSPACE"),
                                     "/", TestEnvironmentValue("FAKE_CHECK"))},
              .batch = 2};
    for (std::string_view below : {"", "/results", "/results/generic"}) {
      ASSERT_THAT(MakeDirectory(absl::StrCat(suite_.directory, below)), IsOk());
    }
    ASSERT_THAT(WriteStringToFile(Path("calls"), ""), IsOk());
    // This process has an input, of which `check` is to see nothing.
    ASSERT_THAT(WriteStringToFile(Path("input"), "some"), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor input,
                         BackingOpenat(DirFd::kCwd, Path("input"), O_RDONLY));
    ASSERT_THAT(syscalls::dup2(input, STDIN_FILENO), IsOk());
  }
  void TearDown() override { RemoveAll(suite_.directory); }

  std::string Path(std::string_view name) const {
    return absl::StrCat(suite_.directory, "/", name);
  }

  // Runs `ids`, of which the file `plan` says what each does.
  absl::StatusOr<std::vector<XfstestsResult>> Run(
      std::string_view plan, const std::vector<std::string> &ids) {
    EXPECT_THAT(WriteStringToFile(Path("plan"), plan), IsOk());
    return RunXfstests(suite_, ids, [this] {
      ++resets_;
      return absl::OkStatus();
    });
  }

  XfstestsSuite suite_;
  int resets_ = 0;
};

TEST_F(RunXfstestsTest, EachTestHasItsResult) {
  EXPECT_THAT(
      Run("generic/002 fail\ngeneric/003 notrun\n",
          {"generic/001", "generic/002", "generic/003"}),
      IsOkAndHolds(ElementsAre(Result("generic/001", XfstestsOutcome::kPass),
                               Result("generic/002", XfstestsOutcome::kFail,
                                      "generic/002.full:\none\ntwo\n"),
                               Result("generic/003", XfstestsOutcome::kNotRun,
                                      "needs NGB on /mnt"))));
  // Two at a time, each time with a new scratch file system.
  EXPECT_THAT(ReadFileToString(Path("calls")),
              IsOkAndHolds("generic/001 generic/002\ngeneric/003\n"));
  EXPECT_EQ(resets_, 2);
}

TEST_F(RunXfstestsTest, ATestThatCheckWasInterruptedInRunsAgainAlone) {
  EXPECT_THAT(
      Run("generic/002 interrupt-once\n",
          {"generic/001", "generic/002", "generic/003"}),
      IsOkAndHolds(ElementsAre(Result("generic/001", XfstestsOutcome::kPass),
                               Result("generic/002", XfstestsOutcome::kPass),
                               Result("generic/003", XfstestsOutcome::kPass))));
  EXPECT_THAT(
      ReadFileToString(Path("calls")),
      IsOkAndHolds("generic/001 generic/002\ngeneric/002\ngeneric/003\n"));
  EXPECT_EQ(resets_, 3);
}

TEST_F(RunXfstestsTest, ATestThatNeverEndsHasNoResult) {
  EXPECT_THAT(Run("generic/001 interrupt\n", {"generic/001"}),
              IsOkAndHolds(ElementsAre(
                  Result("generic/001", XfstestsOutcome::kNoResult,
                         AllOf(HasSubstr("check ended without a result:\n"),
                               HasSubstr("Interrupted!"))))));
}

// A daemon of the last mount has check's output, and is no reason to wait.
TEST_F(RunXfstestsTest, ADaemonThatOutlivesCheckDoesNotHoldTheRun) {
  ASSERT_THAT(BackingMknodat(DirFd::kCwd, Path("daemon"), kOwnersFifo, 0),
              IsOk());
  EXPECT_THAT(
      Run("generic/001 daemon\n", {"generic/001"}),
      IsOkAndHolds(ElementsAre(Result("generic/001", XfstestsOutcome::kPass))));
  EXPECT_THAT(WriteStringToFile(Path("daemon"), ""), IsOk());
}

// A test that did not run once and does now has passed.
TEST_F(RunXfstestsTest, WhatAnEarlierRunLeftDoesNotCount) {
  ASSERT_THAT(Run("generic/001 notrun\n", {"generic/001"}), IsOk());
  EXPECT_THAT(
      Run("", {"generic/001"}),
      IsOkAndHolds(ElementsAre(Result("generic/001", XfstestsOutcome::kPass))));
}

TEST_F(RunXfstestsTest, TheLogHasWhatCheckPrintsAndMoreOfAWrongOutput) {
  testing::internal::CaptureStdout();
  absl::StatusOr<std::vector<XfstestsResult>> results =
      Run("generic/001 fail\n", {"generic/001"});
  std::string log = testing::internal::GetCapturedStdout();
  ASSERT_THAT(results, IsOk());
  EXPECT_THAT(
      log, HasSubstr("generic/001       - output mismatch (40 lines shown)\n"));
}

// The last name in the log of a guest that was stopped is the test that hung.
TEST_F(RunXfstestsTest, TheLogNamesATestWhileItRuns) {
  ASSERT_THAT(BackingMknodat(DirFd::kCwd, Path("log"), kOwnersFifo, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor log,
                       BackingOpenat(DirFd::kCwd, Path("log"), O_RDWR));
  ASSERT_OK_AND_ASSIGN(FileDescriptor output,
                       syscalls::dup(BorrowedFd(STDOUT_FILENO).get()));
  static_cast<void>(std::fflush(stdout));
  ASSERT_THAT(syscalls::dup2(log, STDOUT_FILENO), IsOk());
  absl::StatusOr<std::vector<XfstestsResult>> results =
      Run("generic/001 watch\n", {"generic/001"});
  static_cast<void>(std::fflush(stdout));
  ASSERT_THAT(syscalls::dup2(output, STDOUT_FILENO), IsOk());
  EXPECT_THAT(
      results,
      IsOkAndHolds(ElementsAre(Result("generic/001", XfstestsOutcome::kPass))));
}

TEST_F(RunXfstestsTest, TellsWhichTestsHaveEnded) {
  std::vector<std::string> ended;
  suite_.ended = [&](std::string_view id) { ended.emplace_back(id); };
  ASSERT_THAT(Run("generic/001 notrun\ngeneric/003 interrupt-once\n",
                  {"generic/001", "generic/002", "generic/003"}),
              IsOk());
  EXPECT_THAT(ended, ElementsAre("generic/001", "generic/002", "generic/003"));
}

TEST_F(RunXfstestsTest, AScratchThatCannotBeMadeEndsTheRun) {
  std::vector<std::string> ids = {"generic/001"};
  EXPECT_THAT(RunXfstests(suite_, ids,
                          []() -> absl::Status {
                            return ResourceExhaustedErrorBuilder() << "mkfs";
                          }),
              StatusIs(absl::StatusCode::kResourceExhausted));
  EXPECT_THAT(ReadFileToString(Path("calls")), IsOkAndHolds(IsEmpty()));
}

TEST_F(RunXfstestsTest, ABatchOfNothingIsRefused) {
  suite_.batch = 0;
  EXPECT_THAT(Run("", {"generic/001"}),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace dcfs
