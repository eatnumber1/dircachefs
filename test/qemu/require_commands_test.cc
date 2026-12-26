// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of guest/lib.sh's require_commands gate: sources the
// real lib.sh and calls the real require_commands with one name that is not a
// command, then with names that all are. It must report the missing name in
// the exact `TEST guest-commands FAIL` line and set FAILED=1 (the guest's
// exit status). Environment, from BUILD.bazel: BUSYBOX, LIB_SH.
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/busybox_shell.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::testing::Eq;
using ::testing::HasSubstr;

class RequireCommandsTest : public testing::Test {
 protected:
  void SetUp() override {
    lib_sh_ = TestEnvironmentValue("LIB_SH");
    // No applets: the PATH holds two commands that exist and nothing else.
    ASSERT_OK_AND_ASSIGN(BusyboxShell shell, BusyboxShell::Create({}));
    shell_ = std::make_unique<BusyboxShell>(std::move(shell));
    ASSERT_THAT(shell_->AddCommand("present-a", "exit 0\n"),
                absl_testing::IsOk());
    ASSERT_THAT(shell_->AddCommand("present-b", "exit 0\n"),
                absl_testing::IsOk());
  }

  // Runs require_commands NAME... from the real lib.sh in a fresh sh whose
  // PATH is only the work directory's bin; its output and "FAILED=<n>".
  std::string Run(const std::vector<std::string> &names) {
    std::vector<std::string> args = {lib_sh_};
    args.insert(args.end(), names.begin(), names.end());
    absl::StatusOr<std::string> out = shell_->Output(R"(
    FAILED=0
    . "$1" >/dev/null 2>&1 || true
    FAILED=0
    shift
    require_commands "$@"
    echo "FAILED=${FAILED}"
  )",
                                                     args);
    EXPECT_THAT(out, absl_testing::IsOk());
    return out.ok() ? *out : "";
  }

  std::string lib_sh_;
  std::unique_ptr<BusyboxShell> shell_;
};

TEST_F(RequireCommandsTest, MissingCommandsAreNamedAndFailTheRun) {
  EXPECT_THAT(Run({"present-a", "no-such-one", "present-b", "no-such-two"}),
              Eq("TEST guest-commands FAIL (not in this guest: no-such-one "
                 "no-such-two)\nFAILED=1\n"));
}

TEST_F(RequireCommandsTest, PresentCommandsAreAccepted) {
  EXPECT_THAT(Run({"present-a", "present-b"}), Eq("FAILED=0\n"));
}

// pynfs.sh runs in a Debian chroot whose PATH has no /usr/local/bin, where
// install_dcfs_into puts testutil: the check names it by its path (a bare
// name was reported missing in every run, passing ones too).
TEST_F(RequireCommandsTest, PynfsScriptChecksTestutilWhereTheGuestPutsIt) {
  for (std::string_view name : {"python3", "rpcbind", "rpc.idmapd", "rpc.nfsd",
                                "rpc.mountd", "exportfs", "mount", "umount"}) {
    ASSERT_THAT(shell_->AddCommand(name, "exit 0\n"), absl_testing::IsOk());
  }
  absl::StatusOr<std::string> out = shell_->Output(
      R"("$2" sh "$1" 2>&1)",
      {TestEnvironmentValue("PYNFS_SH"), TestEnvironmentValue("BUSYBOX")});
  ASSERT_THAT(out, absl_testing::IsOk());
  EXPECT_THAT(*out, HasSubstr("not in this guest: /usr/local/bin/testutil)"));
}

// Every image that sources lib.sh has /bin/drop_caches next to testutil, or in
// the rootfs images /usr/local/bin/drop_caches: a drop_caches that cannot run
// its program fails the run, instead of printing "not found" and letting a
// check that expects a device read pass or fail for another reason.
TEST_F(RequireCommandsTest, DropCachesFailsTheRunWhereItsProgramIsMissing) {
  ASSERT_THAT(shell_->AddCommand("sync", "exit 0\n"), absl_testing::IsOk());
  absl::StatusOr<std::string> out = shell_->Output(R"sh(
    FAILED=0
    . "$1" >/dev/null 2>&1 || true
    FAILED=0
    TESTUTIL=/no/such/dir/testutil
    drop_caches 2>/dev/null
    echo "FAILED=${FAILED}"
  )sh",
                                                   {lib_sh_});
  ASSERT_THAT(out, absl_testing::IsOk());
  EXPECT_THAT(*out, HasSubstr("TEST drop-caches FAIL"));
  EXPECT_THAT(*out, HasSubstr("FAILED=1"));
}

TEST_F(RequireCommandsTest, DropCachesRunsTheProgramNextToTestutil) {
  ASSERT_THAT(shell_->AddCommand("sync", "exit 0\n"), absl_testing::IsOk());
  ASSERT_THAT(shell_->AddCommand("drop_caches", "echo dropped\n"),
              absl_testing::IsOk());
  absl::StatusOr<std::string> out = shell_->Output(R"sh(
    TESTUTIL=$(dirname "$(command -v drop_caches)")/testutil
    FAILED=0
    . "$1" >/dev/null 2>&1 || true
    FAILED=0
    drop_caches
    echo "FAILED=${FAILED}"
  )sh",
                                                   {lib_sh_});
  ASSERT_THAT(out, absl_testing::IsOk());
  EXPECT_THAT(*out, Eq("dropped\nFAILED=0\n"));
}

}  // namespace
}  // namespace dcfs
