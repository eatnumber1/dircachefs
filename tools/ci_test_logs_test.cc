// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a CI job keeps and says of its tests (tools/ci_test_logs.h), over a
// tree shaped like bazel-testlogs, where Bazel leaves the outputs read-only
// (files 0444 in directories 0555). CI's coverage job once lost 157 files of
// its artifact to a copy that refused the second file of such a directory.
#include "tools/ci_test_logs.h"

#include <linux/limits.h>
#include <sys/types.h>

#include <future>
#include <string>
#include <string_view>
#include <utility>

#include "absl/log/check.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/directories.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Not;

// chosen: any user but root.
constexpr uid_t kOtherUser = 1000;

class CiTestLogsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(work_, ScriptNewDirectory("work"));
  }

  std::string work_;
};

TEST_F(CiTestLogsTest, EveryFileOfAReadOnlyTreeIsCopied) {
  constexpr mode_t kReadOnlyFile = 0444;
  constexpr mode_t kReadOnlyDirectory = 0555;
  constexpr mode_t kWritable = 0755;
  std::string outputs = work_ + "/real-testlogs/dcfs/a_test/test.outputs";
  for (const auto &[file, contents] :
       {std::pair<std::string_view, std::string_view>{"../test.log", "log\n"},
        {"../test.xml", "xml\n"},
        {"../other", "other\n"},
        {"serial.log", "serial\n"},
        {"qemu-__dcfs_a_test.dat", "coverage\n"},
        {"qemu-__dcfs_a_test-boot2.dat", "other\n"}}) {
    std::string path = absl::StrCat(outputs, "/", file);
    ASSERT_THAT(MakeDirectoryPath(outputs), IsOk());
    ASSERT_THAT(ScriptWriteFile(path, contents), IsOk());
    ASSERT_THAT(syscalls::chmod(path, kReadOnlyFile), IsOk());
  }
  ASSERT_THAT(syscalls::chmod(outputs, kReadOnlyDirectory), IsOk());
  std::string checkout = work_ + "/checkout";
  ASSERT_THAT(MakeDirectoryPath(checkout), IsOk());
  ASSERT_THAT(
      syscalls::symlink(work_ + "/real-testlogs", checkout + "/bazel-testlogs"),
      IsOk());

  // A second failed run of the same name copies over the first's.
  for (int run = 0; run < 2; ++run) {
    EXPECT_THAT(CopyTestLogs(checkout + "/bazel-testlogs", checkout + "/kept"),
                IsOk());
  }
  for (const auto &[file, contents] :
       {std::pair<std::string_view, std::string_view>{"test.log", "log\n"},
        {"test.xml", "xml\n"},
        {"test.outputs/serial.log", "serial\n"},
        {"test.outputs/qemu-__dcfs_a_test.dat", "coverage\n"},
        {"test.outputs/qemu-__dcfs_a_test-boot2.dat", "other\n"}}) {
    EXPECT_THAT(
        ScriptReadFile(absl::StrCat(checkout, "/kept/dcfs/a_test/", file)),
        IsOkAndHolds(contents))
        << file;
  }
  EXPECT_THAT(ScriptReadFile(checkout + "/kept/dcfs/a_test/other"),
              Not(IsOk()));
  // So that the test's directory can be removed.
  EXPECT_THAT(syscalls::chmod(outputs, kWritable), IsOk());
}

TEST_F(CiTestLogsTest, AFileThatCannotBeCopiedIsNamedAndTheOthersAreKept) {
  for (std::string_view test : {"a", "b", "c"}) {
    ASSERT_THAT(
        ScriptWriteFile(absl::StrCat(work_, "/logs/", test, "/test.log"), test),
        IsOk());
  }
  // A file where the directory of b's copy would be.
  ASSERT_THAT(ScriptWriteFile(work_ + "/kept/b", ""), IsOk());
  EXPECT_THAT(CopyTestLogs(work_ + "/logs", work_ + "/kept"),
              StatusIs(testing::_, HasSubstr("copy /b/test.log")));
  EXPECT_THAT(ScriptReadFile(work_ + "/kept/a/test.log"), IsOkAndHolds("a"));
  EXPECT_THAT(ScriptReadFile(work_ + "/kept/c/test.log"), IsOkAndHolds("c"));
}

// Its copy is a link to a device that is always full, or a directory.
TEST_F(CiTestLogsTest, ACopyThatCannotBeWrittenIsNamed) {
  ASSERT_THAT(ScriptWriteFile(work_ + "/logs/a/outputs.zip", "zip"), IsOk());
  std::string copy = work_ + "/kept/a/outputs.zip";
  ASSERT_THAT(MakeDirectoryPath(work_ + "/kept/a"), IsOk());
  ASSERT_THAT(syscalls::symlink("/dev/full", copy), IsOk());
  EXPECT_THAT(CopyTestLogs(work_ + "/logs", work_ + "/kept"),
              StatusIs(testing::_, HasSubstr("copy /a/outputs.zip: ")));
  ASSERT_THAT(syscalls::unlink(copy), IsOk());
  ASSERT_THAT(MakeDirectoryPath(copy), IsOk());
  EXPECT_THAT(CopyTestLogs(work_ + "/logs", work_ + "/kept"),
              StatusIs(testing::_, HasSubstr("copy /a/outputs.zip: ")));
}

// Root may read every file, so the reads are made with another user's rights.
TEST_F(CiTestLogsTest, ALogThatCannotBeReadIsSaid) {
  std::string log = work_ + "/logs/a/test.log";
  ASSERT_THAT(ScriptWriteFile(log, "PASS\n"), IsOk());
  ASSERT_THAT(syscalls::chmod(log, 0), IsOk());
  auto [line, kept] =
      std::async(std::launch::async, [&] {
        if (syscalls::getuid() == 0) CHECK_OK(syscalls::setfsuid(kOtherUser));
        return std::pair(AcceleratorOf(work_ + "/logs"),
                         CopyTestLogs(work_ + "/logs", work_ + "/kept"));
      }).get();
  EXPECT_THAT(line, AllOf(HasSubstr("0 ran under TCG (not all read: "),
                          HasSubstr("a/test.log")));
  EXPECT_THAT(kept, StatusIs(testing::_, HasSubstr("copy /a/test.log: ")));
}

TEST_F(CiTestLogsTest, ADirectoryThatCannotBeReadIsSaid) {
  ASSERT_THAT(ScriptWriteFile(work_ + "/logs/a-name", ""), IsOk());
  // No directory; and one whose path is so long that no path of a file in it
  // is short enough for the kernel.
  std::string dots = work_ + "/logs";
  while (dots.size() + 2 < PATH_MAX - 1) dots += "/.";
  for (const std::string &logs : {work_ + "/logs/a-name", dots}) {
    EXPECT_THAT(AcceleratorOf(logs),
                HasSubstr("accelerator: no test ran (not all read: "));
    EXPECT_THAT(CopyTestLogs(logs, work_ + "/kept"), Not(IsOk()));
  }
}

TEST_F(CiTestLogsTest, NoLogsAreNothingToKeep) {
  EXPECT_THAT(CopyTestLogs(work_ + "/absent", work_ + "/kept"), IsOk());
  EXPECT_THAT(ListDirectory(work_ + "/kept"), Not(IsOk()));
}

TEST_F(CiTestLogsTest, TheAcceleratorIsCountedByTheFallbacksLine) {
  EXPECT_EQ(AcceleratorOf(work_ + "/absent"), "accelerator: no test ran");
  for (const auto &[file, text] :
       {std::pair<std::string_view, std::string_view>{"a/test.log", "PASS\n"},
        {"b/test.log", "x\nrun-qemu.sh: using tcg (no usable /dev/kvm)\n"},
        {"c/shard_1_of_2/test.log", "PASS\n"},
        {"b/test.outputs/serial.log", "run-qemu.sh: using tcg\n"}}) {
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(work_, "/logs/", file), text),
                IsOk());
  }
  EXPECT_EQ(AcceleratorOf(work_ + "/logs"),
            "accelerator: 2 of 3 test logs show no TCG fallback (KVM), 1 ran "
            "under TCG");
}

}  // namespace
}  // namespace dcfs
