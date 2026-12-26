// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The programs of SibylFS (guest/sibylfs.h) on scripts and traces written here,
// in a directory of the guest's disk.
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/sibylfs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::Field;
using ::testing::HasSubstr;

class SibylfsRunTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_THAT(PrepareSibylfs(SibylfsInGuest()), IsOk());
  }

  // Runs `script` in a new directory.
  static absl::StatusOr<SibylfsResult> Run(std::string_view script) {
    std::string path = absl::StrCat(SibylfsInGuest().work, "/script");
    EXPECT_THAT(WriteStringToFile(path, script), IsOk());
    return RunSibylfsScript(SibylfsInGuest(), path,
                            absl::StrCat(TestTmp(), "/root"));
  }

  // What the checker says of `trace`.
  static SibylfsResult Check(std::string_view trace) {
    std::string path = absl::StrCat(SibylfsInGuest().work, "/written");
    EXPECT_THAT(WriteStringToFile(path, trace), IsOk());
    absl::StatusOr<ProgramRun> run =
        RunProgram(SibylfsInGuest().check,
                   {{"fs_test_check", "-arch", "linux", "--root", path}},
                   Capture::kOutput);
    EXPECT_THAT(run, IsOk());
    return run.ok() ? ReadSibylfsCheck(run->output) : SibylfsResult();
  }
};

auto Verdict(SibylfsVerdict verdict) {
  return Field("verdict", &SibylfsResult::verdict, verdict);
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_F(SibylfsRunTest, TheCheckerAllowsRejectsAndCannotReadATrace) {
  constexpr std::string_view kMade = "mkdir \"/foo\" 0o777\nTau\nRV_none\n";
  EXPECT_THAT(Check(absl::StrCat("@type trace\n", kMade)),
              Verdict(SibylfsVerdict::kAllowed));
  // The second one must fail.
  EXPECT_THAT(Check(absl::StrCat("@type trace\n", kMade, kMade)),
              AllOf(Verdict(SibylfsVerdict::kRejected),
                    Field("reason", &SibylfsResult::reason,
                          HasSubstr("allowed are only: EEXIST"))));
  EXPECT_THAT(Check("this is not a trace\n"), Verdict(SibylfsVerdict::kNone));
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_F(SibylfsRunTest, AScriptRunsAndLeavesNothing) {
  EXPECT_THAT(Run("@type script\n"
                  "mkdir \"/d1\" 0o777\n"
                  "open_close \"/d1/f1.txt\" [O_CREAT;O_RDWR] 0o666\n"
                  "unlink \"/d1/f1.txt\"\n"
                  "rmdir \"/d1\"\n"),
              IsOkAndHolds(Verdict(SibylfsVerdict::kAllowed)));
  // The trace has what the script did.
  EXPECT_THAT(ReadFileToString(absl::StrCat(SibylfsInGuest().work, "/trace")),
              IsOkAndHolds(HasSubstr("rmdir \"/d1\"")));
  EXPECT_THAT(ListDirectory(absl::StrCat(TestTmp(), "/root")),
              absl_testing::StatusIs(absl::StatusCode::kNotFound));
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_F(SibylfsRunTest, AScriptHasUsersAndGroups) {
  EXPECT_THAT(Run("@type script\n"
                  "Pid 2 -> create (User_id 1) (Group_id 1)\n"
                  "add_user_to_group (User_id 1) (Group_id 1)\n"
                  "Pid 2 -> mkdir \"d\" 0o777\n"
                  "stat \"d\"\n"),
              IsOkAndHolds(Verdict(SibylfsVerdict::kAllowed)));
}

}  // namespace
}  // namespace dcfs
