// SPDX-License-Identifier: MIT
// The spool_runner program in a guest: its usage, its lock, and one pass over
// a spool with --once. GitOperations and the Runner are spool_git_test's and
// spool_runner_test's; this is the program around them.

#include <fcntl.h>
// WIFEXITED and WEXITSTATUS: misc-include-cleaner attributes the POSIX macros
// to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/spool_runner.h"

namespace dcfs::spool {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;

// Where qemu_cc_test puts the test's data in the guest
// (test/qemu/qemu_cc_test.bzl).
constexpr std::string_view kProgram = "/test/data/spool_runner_main";
constexpr std::string_view kId = "1730412345123456789-4242-3";
constexpr mode_t kDirMode = 0700;
constexpr mode_t kFileMode = 0644;

class SpoolRunnerMainTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_,
                         syscalls::mkdtemp("/tmp/spool_runner_main.XXXXXX"));
    spool_ = root_ + "/spool";
    ASSERT_THAT(syscalls::mkdir(spool_, kDirMode), IsOk());
  }

  void TearDown() override { testonly::RemoveAll(root_); }

  // The program's exit status and its output, both streams.
  struct Exit {
    int code = -1;
    std::string output;
  };

  static Exit Run(std::vector<std::string> args) {
    std::vector<std::string> argv = {std::string(kProgram)};
    argv.insert(argv.end(), args.begin(), args.end());
    absl::StatusOr<ProgramRun> run =
        RunProgram(kProgram, argv, Capture::kOutput);
    EXPECT_THAT(run, IsOk());
    if (!run.ok()) return {};
    EXPECT_TRUE(WIFEXITED(run->wait_status));
    return {.code = WEXITSTATUS(run->wait_status),
            .output = std::move(run->output)};
  }

  // The flags of a runner over this spool, then `more`. The repositories are
  // not there: the tests' requests are refused by their fields, before any
  // git runs.
  std::vector<std::string> Flags(std::vector<std::string> more = {}) const {
    std::vector<std::string> flags = {"--spool=" + spool_,
                                      "--main_checkout=" + root_ + "/main",
                                      "--runner_checkout=" + root_ + "/runner",
                                      "--lanes=" + root_ + "/lanes", "--once"};
    flags.insert(flags.end(), more.begin(), more.end());
    return flags;
  }

  std::string root_;
  std::string spool_;
};

TEST_F(SpoolRunnerMainTest, AMissingDirectoryIsAUsageError) {
  Exit run = Run({"--spool=" + spool_, "--once"});
  EXPECT_EQ(run.code, 2);
  EXPECT_THAT(run.output, HasSubstr("usage: spool_runner --spool=DIR"));
  Exit extra = Run(Flags({"stray-argument"}));
  EXPECT_EQ(extra.code, 2);
}

TEST_F(SpoolRunnerMainTest, OnceAnswersWhatWaitsAndExits) {
  ASSERT_THAT(syscalls::mkdir(spool_ + "/incoming", kDirMode), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor request,
      syscalls::open(absl::StrCat(spool_, "/incoming/", kId, ".json"),
                     O_WRONLY | O_CREAT | O_EXCL, kFileMode));
  std::string text = absl::StrCat(
      R"({"id":")", kId, R"(","kind":"check","lane":"1","branch":"main"})");
  ASSERT_THAT(backing::Write(request, text.data(), text.size()), IsOk());
  ASSERT_THAT(request.Close(), IsOk());

  Exit run = Run(Flags());

  EXPECT_EQ(run.code, 0) << run.output;
  EXPECT_THAT(testonly::ReadFileToString(
                  absl::StrCat(spool_, "/answers/", kId, ".json")),
              IsOkAndHolds(HasSubstr(R"(branch must not be \"main\")")));
}

TEST_F(SpoolRunnerMainTest, ASecondRunnerIsRefused) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor lock, LockSpool(spool_));
  Exit run = Run(Flags());
  EXPECT_EQ(run.code, 1);
  EXPECT_THAT(run.output, HasSubstr("another runner holds"));
}

TEST_F(SpoolRunnerMainTest, ASpoolThatIsNotThereIsAnError) {
  testonly::RemoveAll(spool_);
  Exit run = Run(Flags());
  EXPECT_EQ(run.code, 1);
  EXPECT_THAT(run.output, HasSubstr("spool.lock"));
}

}  // namespace
}  // namespace dcfs::spool
