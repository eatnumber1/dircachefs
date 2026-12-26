// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The LTP runner (test/qemu/guest/ltp.h) over cases written here, run by the
// guest's own shell.
#include "test/qemu/guest/ltp.h"

#include <sys/types.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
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
using ::testing::Pair;

constexpr mode_t kProgramMode = 0755;
constexpr mode_t kPlainFileMode = 0644;

class LtpTest : public testing::Test {
 protected:
  void SetUp() override {
    work_ = absl::StrCat(TestEnvironmentValue("TEST_TMPDIR"), "/ltp");
    ASSERT_THAT(MakeDirectory(work_), IsOk());
    ASSERT_THAT(MakeDirectory(Programs()), IsOk());
    ASSERT_THAT(MakeDirectory(Root()), IsOk());
  }
  void TearDown() override { RemoveAll(work_); }

  std::string Programs() const { return absl::StrCat(work_, "/programs"); }
  std::string Root() const { return absl::StrCat(work_, "/root"); }

  void AddCase(std::string_view name, std::string_view script,
               mode_t mode = kProgramMode) {
    std::string path = absl::StrCat(Programs(), "/", name);
    std::string shell = absl::StrCat(TestEnvironmentValue("TEST_SRCDIR"), "/",
                                     TestEnvironmentValue("TEST_WORKSPACE"),
                                     "/", TestEnvironmentValue("LTP_BUSYBOX"));
    ASSERT_THAT(
        WriteStringToFile(path, absl::StrCat("#!", shell, " sh\n", script)),
        IsOk());
    ASSERT_THAT(syscalls::chmod(path, mode), IsOk());
  }

 private:
  std::string work_;
};

auto Result(LtpVerdict verdict, std::string_view reason) {
  return AllOf(Field("verdict", &LtpResult::verdict, verdict),
               Field("reason", &LtpResult::reason, reason));
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_F(LtpTest, TheLockCasesAreTheFilesNamedLikeThem) {
  AddCase("flock01", "");
  AddCase("fcntl05", "");
  AddCase("dcfs", "");
  EXPECT_THAT(LtpLockCases(Programs()),
              IsOkAndHolds(ElementsAre("fcntl05", "flock01")));
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_F(LtpTest, NoLockCaseIsAnError) {
  AddCase("dcfs", "");
  EXPECT_THAT(LtpLockCases(Programs()), StatusIs(absl::StatusCode::kNotFound));
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_F(LtpTest, TheExitStatusIsTheVerdict) {
  AddCase("fcntl01", "exit 0");
  AddCase("fcntl02", "exit 2");
  AddCase("fcntl03", "echo 'fcntl03 1 TCONF : not here'; exit 32");
  AddCase("fcntl04", "exit 32");
  AddCase("fcntl05", "kill -9 $$");
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> cases,
                       LtpLockCases(Programs()));
  EXPECT_THAT(RunLtp(Programs(), cases, Root()),
              IsOkAndHolds(ElementsAre(
                  Pair("fcntl01", Result(LtpVerdict::kPass, "")),
                  Pair("fcntl02", Result(LtpVerdict::kFail, "exited 2")),
                  Pair("fcntl03", Result(LtpVerdict::kSkip, "not here")),
                  Pair("fcntl04", Result(LtpVerdict::kSkip, "")),
                  Pair("fcntl05",
                       Result(LtpVerdict::kFail, "was killed by signal 9")))));
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_F(LtpTest, ACaseRunsInADirectoryOfItsOwn) {
  AddCase("flock01", R"(echo made >file; [ "$TMPDIR" = "$PWD" ])");
  EXPECT_THAT(RunLtp(Programs(), {{"flock01"}}, Root()),
              IsOkAndHolds(
                  ElementsAre(Pair("flock01", Result(LtpVerdict::kPass, "")))));
  EXPECT_THAT(ReadFileToString(absl::StrCat(Root(), "/flock01/file")),
              IsOkAndHolds("made\n"));
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_F(LtpTest, ACaseHasMoreTimeThanLtpGivesByItself) {
  AddCase("flock01", R"([ "$LTP_TIMEOUT_MUL" -gt 1 ])");
  EXPECT_THAT(RunLtp(Programs(), {{"flock01"}}, Root()),
              IsOkAndHolds(
                  ElementsAre(Pair("flock01", Result(LtpVerdict::kPass, "")))));
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_F(LtpTest, ACaseThatCannotRunIsAnErrorAndNoVerdict) {
  EXPECT_THAT(RunLtp(Programs(), {{"flock01"}}, Root()),
              StatusIs(absl::StatusCode::kNotFound));
  AddCase("flock02", "", kPlainFileMode);
  EXPECT_THAT(
      RunLtp(Programs(), {{"flock02"}}, Root()),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("flock02")));
}

}  // namespace
}  // namespace dcfs
