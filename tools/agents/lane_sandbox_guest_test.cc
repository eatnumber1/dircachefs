// SPDX-License-Identifier: MIT
// lane_sandbox_launcher end to end with the pinned bubblewrap, in a QEMU
// guest where the test is root: what the command sees, what it does not, and
// that killing the launcher ends everything inside, a daemonized process too.
//
// The guest's / is the initramfs, which bubblewrap cannot pivot_root away
// from (pivot_root(2): EINVAL when the old root is the rootfs), so each run
// starts like switch_root: a new mount namespace, the host directory of the
// test moved onto /, and busybox's chroot into it (EnterHostRoot). That
// directory holds /usr (busybox, the launcher, bubblewrap, the probe), which
// the sandbox binds, and the fixtures (HOME, the lane, "the main checkout"
// and "another lane"). The guest has no /dev/kvm, and no test here uses nested
// KVM: the devices the launcher binds are the ones it is told to
// (`--devices`), and the test makes its own character device node in the
// guest's /dev to see that the list, and only the list, decides.

#include "tools/agents/testonly/lane_sandbox_guest.h"

#include <fcntl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <csignal>
#include <cstddef>
#include <initializer_list>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/lane_sandbox_pinned.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::MatchesRegex;
using ::testing::Not;
using ::testing::UnorderedElementsAre;
using testonly::CopyExecutable;
using testonly::Finish;
using testonly::MakeDirectories;
using testonly::Outcome;
using testonly::Start;
using testonly::Started;
using testonly::WriteFile;

// The guest's own programs and the files `data` put in it
// (test/qemu/qemu_cc_test.bzl).
using testonly::kGuestBusybox;
constexpr std::string_view kBwrapData = "/test/data/root/usr/bin/bwrap.static";
constexpr std::string_view kLauncherData =
    "/test/data/lane_sandbox_launcher_static";
constexpr std::string_view kProbeData = "/test/data/lane_sandbox_probe";
constexpr std::string_view kBusyboxApplets[] = {"true", "false", "touch"};

// Where things are inside the sandbox, which is also where the launcher sees
// them; the test sees them below the host directory.
constexpr std::string_view kBwrap = "/usr/bin/bwrap";
constexpr std::string_view kLauncher = "/usr/bin/lane_sandbox_launcher";
constexpr std::string_view kProbe = "/usr/bin/probe";
constexpr std::string_view kHome = "/home";
constexpr std::string_view kCache = "/home/.cache/bazel";
constexpr std::string_view kMain = "/main";
constexpr std::string_view kLane = "/main/lanes/lane-1";
constexpr std::string_view kOtherLane = "/main/lanes/lane-2";
constexpr std::string_view kCredentialText = "the-secret-token-contents";

constexpr mode_t kExecutableMode = 0755;
constexpr mode_t kDataMode = 0644;
constexpr mode_t kPrivateMode = 0600;

class LaneSandboxGuestTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(host_, syscalls::mkdtemp("/tmp/lane_host.XXXXXX"));
    // The launcher is to find its runfiles where the test puts them.
    ASSERT_EQ(unsetenv("RUNFILES_DIR"), 0);
    ASSERT_EQ(unsetenv("RUNFILES_MANIFEST_FILE"), 0);
    for (std::string_view dir : std::initializer_list<std::string_view>{
             "/usr/bin", "/proc", "/dev", "/tmp", "/cov", kCache, "/home/.ssh",
             kLane, kOtherLane}) {
      ASSERT_THAT(MakeDirectories(Outside(dir)), IsOk());
    }
    ASSERT_THAT(CopyExecutable(kGuestBusybox, Outside("/usr/bin/busybox")),
                IsOk());
    for (std::string_view applet : kBusyboxApplets) {
      ASSERT_THAT(syscalls::symlink("busybox",
                                    Outside(absl::StrCat("/usr/bin/", applet))),
                  IsOk());
    }
    ASSERT_THAT(CopyExecutable(kBwrapData, Outside(kBwrap)), IsOk());
    ASSERT_THAT(CopyExecutable(kLauncherData, Outside(kLauncher)), IsOk());
    ASSERT_THAT(CopyExecutable(kProbeData, Outside(kProbe)), IsOk());
    ASSERT_THAT(WriteFile(Outside("/main/AGENTS.md"), "main", kDataMode),
                IsOk());
    ASSERT_THAT(
        WriteFile(Outside("/main/lanes/lane-2/AGENTS.md"), "other", kDataMode),
        IsOk());
    ASSERT_THAT(
        WriteFile(Outside("/home/.ssh/id_ed25519"), "key", kPrivateMode),
        IsOk());
    ASSERT_THAT(
        WriteFile(Outside("/home/.cache/bazel/from_host"), "cached", kDataMode),
        IsOk());
    ASSERT_THAT(WriteFile(Outside(credential_), kCredentialText, kPrivateMode),
                IsOk());
  }

  // The guest's /tmp is a tmpfs that goes with the guest; a run that cannot
  // remove its directory loses nothing, but a long suite would hold the
  // copies of the programs.
  void TearDown() override { testonly::RemoveAll(host_); }

  // Where the test sees what the sandbox sees at `inside`.
  std::string Outside(std::string_view inside) const {
    return absl::StrCat(host_, inside);
  }

  // The launcher's argv, inside the host root, for the fixtures, then
  // `command`.
  std::vector<std::string> Argv(const std::vector<std::string> &command,
                                const std::vector<std::string> &extra = {}) {
    std::vector<std::string> argv = {
        std::string(kLauncher), absl::StrCat("--bwrap=", kBwrap),
        absl::StrCat("--lane=", kLane), absl::StrCat("--home=", kHome),
        absl::StrCat("--bazel_cache=", kCache)};
    argv.insert(argv.end(), extra.begin(), extra.end());
    argv.emplace_back("--");
    argv.insert(argv.end(), command.begin(), command.end());
    return argv;
  }

  absl::StatusOr<Outcome> Run(const std::vector<std::string> &command,
                              const std::vector<std::string> &extra = {}) {
    ASSIGN_OR_RETURN(Started started, Start(host_, Argv(command, extra)));
    return Finish(std::move(started));
  }

  // The probe's answers of one subcommand, one entry per output line.
  absl::StatusOr<std::vector<std::string>> Probe(
      const std::vector<std::string> &args,
      const std::vector<std::string> &extra = {}) {
    std::vector<std::string> command = {std::string(kProbe)};
    command.insert(command.end(), args.begin(), args.end());
    ASSIGN_OR_RETURN(Outcome outcome, Run(command, extra));
    if (outcome.exit_status != 0) {
      return absl::InternalError(
          absl::StrCat("exit ", outcome.exit_status, ": ", outcome.output));
    }
    return std::vector<std::string>(
        absl::StrSplit(outcome.output, '\n', absl::SkipEmpty()));
  }

  std::string host_;
  std::string credential_ = "/home/.claude.json";
};

// --- What the sandbox shows -----------------------------------------------

TEST_F(LaneSandboxGuestTest, TheMainCheckoutAndAnotherLaneAreInvisible) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> lines,
      Probe({"exists", absl::StrCat(kMain, "/AGENTS.md"),
             std::string(kOtherLane), absl::StrCat(kOtherLane, "/AGENTS.md"),
             std::string(kLane), absl::StrCat(kHome, "/.ssh/id_ed25519"),
             std::string(kHome), "/tmp"}));
  EXPECT_THAT(lines, ElementsAre(absl::StrCat(kMain, "/AGENTS.md no"),
                                 absl::StrCat(kOtherLane, " no"),
                                 absl::StrCat(kOtherLane, "/AGENTS.md no"),
                                 absl::StrCat(kLane, " yes"),
                                 absl::StrCat(kHome, "/.ssh/id_ed25519 no"),
                                 absl::StrCat(kHome, " yes"), "/tmp yes"));
}

TEST_F(LaneSandboxGuestTest, OnlyTheLaneIsListedBelowTheMainCheckout) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> lanes,
                       Probe({"list", absl::StrCat(kMain, "/lanes")}));
  EXPECT_THAT(lanes, ElementsAre("lane-1"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> main_entries,
                       Probe({"list", std::string(kMain)}));
  EXPECT_THAT(main_entries, ElementsAre("lanes"));
}

TEST_F(LaneSandboxGuestTest, HomeShowsTheSharedCacheAndNothingElse) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> home,
                       Probe({"list", std::string(kHome)}));
  EXPECT_THAT(home, ElementsAre(".cache"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> cache,
                       Probe({"list", absl::StrCat(kHome, "/.cache")}));
  EXPECT_THAT(cache, ElementsAre("bazel"));
}

TEST_F(LaneSandboxGuestTest, TheLaneIsWritableAndSeenFromOutside) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> lines,
                       Probe({"write", absl::StrCat(kLane, "/made_inside")}));
  EXPECT_THAT(lines, ElementsAre("write ok"));
  EXPECT_THAT(syscalls::stat(Outside(absl::StrCat(kLane, "/made_inside"))),
              IsOk());
}

TEST_F(LaneSandboxGuestTest, TheSharedCacheIsTheHostsOwnNotACopy) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> seen,
                       Probe({"read", absl::StrCat(kCache, "/from_host")}));
  EXPECT_THAT(seen, ElementsAre("cached"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> made,
                       Probe({"write", absl::StrCat(kCache, "/made_inside")}));
  EXPECT_THAT(made, ElementsAre("write ok"));
  EXPECT_THAT(syscalls::stat(Outside(absl::StrCat(kCache, "/made_inside"))),
              IsOk());
}

TEST_F(LaneSandboxGuestTest, UsrIsReadOnly) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> lines,
                       Probe({"write", "/usr/made_inside"}));
  EXPECT_THAT(lines, ElementsAre(absl::StrCat("write ", EROFS)));
}

// --- Credentials ----------------------------------------------------------

TEST_F(LaneSandboxGuestTest, ACredentialFileIsSeenOnlyWhenListedAndReadOnly) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before,
                       Probe({"exists", credential_}));
  EXPECT_THAT(before, ElementsAre(absl::StrCat(credential_, " no")));
  std::vector<std::string> flag = {
      absl::StrCat("--credential_files=", credential_)};
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> contents,
                       Probe({"read", credential_}, flag));
  EXPECT_THAT(contents, ElementsAre(kCredentialText));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> written,
                       Probe({"write", credential_}, flag));
  EXPECT_THAT(written, ElementsAre(absl::StrCat("write ", EROFS)));
  // Nothing else of HOME comes with it.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> home,
                       Probe({"list", std::string(kHome)}, flag));
  EXPECT_THAT(home, UnorderedElementsAre(".cache", ".claude.json"));
}

TEST_F(LaneSandboxGuestTest, TheLauncherNeverPrintsCredentialContents) {
  std::vector<std::string> flag = {
      absl::StrCat("--credential_files=", credential_)};
  // A run that works, one that fails inside, and one the launcher refuses.
  for (std::vector<std::string> command :
       {std::vector<std::string>{"/usr/bin/true"},
        std::vector<std::string>{"/usr/bin/false"},
        std::vector<std::string>{"/nonexistent/program"}}) {
    ASSERT_OK_AND_ASSIGN(Outcome outcome, Run(command, flag));
    EXPECT_THAT(outcome.output, Not(HasSubstr(kCredentialText)));
  }
  ASSERT_OK_AND_ASSIGN(
      Outcome refused,
      Run({"/usr/bin/true"},
          {absl::StrCat("--credential_files=", kHome, "/.missing")}));
  EXPECT_EQ(refused.exit_status, 125) << refused.output;
  EXPECT_THAT(refused.output, Not(HasSubstr(kCredentialText)));
}

// --- Devices --------------------------------------------------------------

// A character device node that the test makes in the guest's own /dev and
// lists in `devices`; the test shows it absent from the sandbox unless listed.
// The numbers are /dev/zero's (devices.txt, "1 char Memory devices", 5 =
// zero), so that the node opens and reads without any driver of its own.
constexpr char kFixtureDevice[] = "/dev/lane_sandbox_fixture";
constexpr unsigned kZeroMajor = 1;
constexpr unsigned kZeroMinor = 5;

TEST_F(LaneSandboxGuestTest, ADeviceIsSeenOnlyWhenListedAndThenItOpens) {
  ASSERT_THAT(
      syscalls::mknodat(DirFd::Cwd(), kFixtureDevice, S_IFCHR | kPrivateMode,
                        makedev(kZeroMajor, kZeroMinor)),
      IsOk());
  absl::Cleanup remove = [] { (void)syscalls::unlink(kFixtureDevice); };
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before,
                       Probe({"exists", kFixtureDevice}));
  EXPECT_THAT(before, ElementsAre(absl::StrCat(kFixtureDevice, " no")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> unlisted_open,
                       Probe({"open", kFixtureDevice}));
  EXPECT_THAT(unlisted_open, ElementsAre("open 2"));  // ENOENT
  std::vector<std::string> flag = {absl::StrCat("--devices=", kFixtureDevice)};
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> after,
                       Probe({"exists", kFixtureDevice}, flag));
  EXPECT_THAT(after, ElementsAre(absl::StrCat(kFixtureDevice, " yes")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> opened,
                       Probe({"open", kFixtureDevice}, flag));
  EXPECT_THAT(opened, ElementsAre(absl::StrCat("open ok chr ", kZeroMajor, ":",
                                               kZeroMinor)));
}

TEST_F(LaneSandboxGuestTest, ADeviceThatIsNotThereIsRefusedNotSkipped) {
  ASSERT_OK_AND_ASSIGN(
      Outcome refused,
      Run({"/usr/bin/true"}, {"--devices=/dev/lane_sandbox_no_such_device"}));
  EXPECT_EQ(refused.exit_status, 125) << refused.output;
  EXPECT_THAT(refused.output, HasSubstr("device"));
}

// --- Environment, namespaces, exit status ---------------------------------

TEST_F(LaneSandboxGuestTest, TheEnvironmentIsHomePathPwdAndTheNamesAskedFor) {
  ASSERT_EQ(setenv("LANE_SANDBOX_GUEST_PASS", "value", 1), 0);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> env,
                       Probe({"env"}, {"--pass_env=LANE_SANDBOX_GUEST_PASS"}));
  std::set<std::string> names;
  for (const std::string &line : env) {
    names.insert(line.substr(0, line.find('=')));
  }
  // PWD is bubblewrap's own, set to the --chdir directory (docs/plan/notes/
  // lane-sandbox-2026-10-27.md, the "environment" row; the PWD= check below
  // shows the value).
  EXPECT_THAT(names, UnorderedElementsAre("HOME", "PATH", "PWD",
                                          "LANE_SANDBOX_GUEST_PASS"));
  EXPECT_THAT(env, Contains("LANE_SANDBOX_GUEST_PASS=value"));
  EXPECT_THAT(env, Contains(absl::StrCat("HOME=", kHome)));
  EXPECT_THAT(env, Contains(absl::StrCat("PWD=", kLane)));
}

TEST_F(LaneSandboxGuestTest, NetworkIsTheGuestsAndTheOtherNamespacesAreNew) {
  for (std::string_view ns : {"net", "user", "pid", "mnt"}) {
    SCOPED_TRACE(ns);
    ASSERT_OK_AND_ASSIGN(std::string guest, syscalls::readlink(absl::StrCat(
                                                "/proc/self/ns/", ns)));
    ASSERT_OK_AND_ASSIGN(
        std::vector<std::string> inside,
        Probe({"readlink", absl::StrCat("/proc/self/ns/", ns)}));
    // `net:[4026531840]`: an answer, not an error text.
    ASSERT_THAT(inside,
                ElementsAre(MatchesRegex(absl::StrCat(ns, ":\\[[0-9]+\\]"))));
    if (ns == "net") {
      EXPECT_EQ(inside[0], guest);
    } else {
      EXPECT_NE(inside[0], guest);
    }
  }
}

TEST_F(LaneSandboxGuestTest, TheExitStatusIsTheCommands) {
  ASSERT_OK_AND_ASSIGN(Outcome ok, Run({"/usr/bin/true"}));
  EXPECT_EQ(ok.exit_status, 0) << ok.output;
  ASSERT_OK_AND_ASSIGN(Outcome failed, Run({"/usr/bin/false"}));
  EXPECT_EQ(failed.exit_status, 1) << failed.output;
}

// --- No host-execution fallback -------------------------------------------

// The command touches a file of the host root; when it did run, outside any
// sandbox, the file is there.
TEST_F(LaneSandboxGuestTest, ABubblewrapThatCannotSetUpRunsNothing) {
  // A program that exits 1 stands for a bubblewrap that dies at setup (a
  // kernel without user namespaces makes the real one exit 1 the same way).
  ASSERT_THAT(WriteFile(Outside("/usr/bin/bwrap_fails"),
                        "#!/usr/bin/busybox sh\nexit 1\n", kExecutableMode),
              IsOk());
  std::vector<std::string> argv = Argv({"/usr/bin/touch", "/ran_on_the_host"});
  argv[1] = "--bwrap=/usr/bin/bwrap_fails";
  ASSERT_OK_AND_ASSIGN(Started started, Start(host_, argv));
  ASSERT_OK_AND_ASSIGN(Outcome outcome, Finish(std::move(started)));
  EXPECT_EQ(outcome.exit_status, 1) << outcome.output;
  EXPECT_THAT(syscalls::stat(Outside("/ran_on_the_host")), Not(IsOk()));
}

// --- The pinned bubblewrap ------------------------------------------------

// The launcher's own runfiles directory, as the runfiles library looks for it
// next to the program (argv[0] + ".runfiles"): the pinned bubblewrap is
// where `PinnedBwrapRlocation` says.
TEST_F(LaneSandboxGuestTest, TheDefaultBubblewrapIsTheOneInTheRunfiles) {
  std::string runfiles = absl::StrCat(kLauncher, ".runfiles/");
  std::string rlocation = lane_sandbox::PinnedBwrapRlocation();
  std::string_view parent = rlocation;
  parent = parent.substr(0, parent.rfind('/'));
  ASSERT_THAT(MakeDirectories(Outside(absl::StrCat(runfiles, parent))), IsOk());
  ASSERT_THAT(
      CopyExecutable(kBwrapData, Outside(absl::StrCat(runfiles, rlocation))),
      IsOk());
  std::vector<std::string> argv = Argv({"/usr/bin/true"});
  argv.erase(argv.begin() + 1);  // no --bwrap
  ASSERT_OK_AND_ASSIGN(Started started, Start(host_, argv));
  ASSERT_OK_AND_ASSIGN(Outcome outcome, Finish(std::move(started)));
  EXPECT_EQ(outcome.exit_status, 0) << outcome.output;
}

TEST_F(LaneSandboxGuestTest, WithoutRunfilesTheLauncherRefusesAndRunsNothing) {
  std::vector<std::string> argv = Argv({"/usr/bin/touch", "/ran_on_the_host"});
  argv.erase(argv.begin() + 1);  // no --bwrap
  ASSERT_OK_AND_ASSIGN(Started started, Start(host_, argv));
  ASSERT_OK_AND_ASSIGN(Outcome outcome, Finish(std::move(started)));
  EXPECT_EQ(outcome.exit_status, 125) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr("refused"));
  EXPECT_THAT(syscalls::stat(Outside("/ran_on_the_host")), Not(IsOk()));
}

// --- Killing the launcher ends everything inside --------------------------

TEST_F(LaneSandboxGuestTest, SigkillOfTheLauncherEndsEveryProcessInsideAnyway) {
  ASSERT_OK_AND_ASSIGN(Started started,
                       Start(host_, Argv({std::string(kProbe), "daemon"})));
  testonly::ExpectSigkillOfTheLauncherEndsEveryProcessInside(
      std::move(started));
}

}  // namespace
}  // namespace dcfs
