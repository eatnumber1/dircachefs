// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs install_dcfs_into of guest/init ($GUEST_INIT) with a cp that fails: an
// image with no room for the programs under test ends the guest with a line
// that says so, and leaves no truncated dcfs to be run.
#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/busybox_shell.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr std::string_view kLibrary = "/usr/lib/ld-linux-x86-64.so.2";

// What the function prints, and FINISHED if it ended the guest, when a cp of
// anything with `failing` in its name fails. With `sanitizer` the guest has a
// library to copy too.
absl::StatusOr<std::string> Install(std::string_view failing, bool sanitizer) {
  ASSIGN_OR_RETURN(std::string init,
                   ScriptReadFile(ScriptPathFromEnv("GUEST_INIT")));
  constexpr std::string_view kEnd = "\n}\n";
  size_t begin = init.find("install_dcfs_into() {");
  size_t end = init.find(kEnd, begin);
  if (begin == std::string::npos || end == std::string::npos) {
    return NotFoundErrorBuilder() << "guest/init has no install_dcfs_into";
  }
  ASSIGN_OR_RETURN(BusyboxShell shell, BusyboxShell::Create({"mkdir"}));
  shell.AddFunction("finish", "echo FINISHED; exit 0;");
  shell.AddFunction("cp", absl::StrCat("case \"$*\" in *", failing,
                                       "*) return 1;; esac; return 0;"));
  shell.AddFunction("find", absl::StrCat("echo ", sanitizer ? kLibrary : ""));
  return shell.Output(
      absl::StrCat(init.substr(begin, end + kEnd.size() - begin),
                   "DCFS_SANITIZER=", sanitizer ? "asan" : "",
                   "\ninstall_dcfs_into \"$1\"\n"),
      {shell.Path("root")});
}

TEST(InstallDcfsTest, CopiesThatWorkSayNothing) {
  EXPECT_THAT(Install("nothing", /*sanitizer=*/false),
              IsOkAndHolds(AllOf(Not(HasSubstr("TEST-FAILED")),
                                 Not(HasSubstr("FINISHED")))));
}

TEST(InstallDcfsTest, AProgramThatCannotBeCopiedEndsTheGuest) {
  EXPECT_THAT(
      Install("dcfs", /*sanitizer=*/false),
      IsOkAndHolds(AllOf(HasSubstr("rootfs margin too small"),
                         HasSubstr("TEST-FAILED"), HasSubstr("FINISHED"))));
}

TEST(InstallDcfsTest, ALibraryThatCannotBeCopiedIsNamed) {
  EXPECT_THAT(Install("ld-linux", /*sanitizer=*/true),
              IsOkAndHolds(AllOf(
                  HasSubstr(kLibrary), HasSubstr("rootfs margin too small"),
                  HasSubstr("TEST-FAILED"), HasSubstr("FINISHED"))));
}

}  // namespace
}  // namespace dcfs
