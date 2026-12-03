// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// lane_sandbox_launcher end to end with the pinned bubblewrap, in a QEMU
// guest where the test is root: what the command sees, what it does not, and
// that killing the launcher ends everything inside, a daemonized process too.
// Problem P2 as it is now
// (docs/plan/notes/lane-containment-model-2026-10-30.md, section 13): the lane
// runs on the host's root filesystem, read-only, and writes only its own
// checkout, the Bazel caches and the host's gate slots; it has a private /tmp
// and its own PID namespace.
//
// The guest's / is the initramfs, which bubblewrap cannot pivot_root away
// from (pivot_root(2): EINVAL when the old root is the rootfs), so each run
// starts like switch_root: a new mount namespace, the host directory of the
// test moved onto /, and busybox's chroot into it (EnterHostRoot). That
// directory is the host root the sandbox binds read-only: /usr (busybox, the
// launcher, bubblewrap, the probe), /etc, and the fixtures (HOME, the lane,
// "the main checkout" and "another lane", the last two outside HOME, so the
// lane sees them read-only). The guest has no /dev/kvm, and no test here uses
// nested KVM: the devices the launcher binds are the ones it is told to
// (`--devices`), and the test makes its own character device node in the
// guest's /dev to see that the list, and only the list, decides.

#include "tools/agents/testonly/lane_sandbox_guest.h"

#include <fcntl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstddef>
#include <initializer_list>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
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
using testonly::StartOptions;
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
constexpr std::string_view kDiskCache = "/home/.cache/bazel-disk-cache";
constexpr std::string_view kBazelisk = "/home/.cache/bazelisk";
// The gate's directory is below /tmp; the tests name another one, so that the
// default (the gate's own, tools/agents/bazel_gate.py, LOCK_DIRECTORY) is a
// test of its own.
constexpr std::string_view kSlots = "/tmp/slots";
constexpr std::string_view kDefaultSlots = "/tmp/opencode/dcfs-bazel-slots";
constexpr std::string_view kMain = "/main";
constexpr std::string_view kLane = "/main/lanes/lane-1";
constexpr std::string_view kOtherLane = "/main/lanes/lane-2";
constexpr std::string_view kCredentialText = "the-secret-token-contents";

constexpr mode_t kExecutableMode = 0755;
constexpr mode_t kDataMode = 0644;
constexpr mode_t kPrivateMode = 0600;
// The numbers of /dev/zero (devices.txt, "1 char Memory devices", 5 = zero), so
// that a character device node the test makes in the guest opens and reads
// without any driver of its own.
constexpr unsigned kZeroMajor = 1;
constexpr unsigned kZeroMinor = 5;
// The device foreman lists for every run (foreman.LANE_SANDBOX_DEVICES). The
// guest has no KVM, so a test that needs it makes a node of this name.
constexpr char kKvmDevice[] = "/dev/kvm";
// The descriptor number the status stream is given as: 3 or more
// (lane_sandbox.h, Config::json_status_fd).
constexpr int kStatusFd = 9;

// The number after `"exit-code":` in bubblewrap's status stream.
std::optional<int> ExitCodeIn(std::string_view status) {
  size_t key = status.find("\"exit-code\"");
  if (key == std::string_view::npos) return std::nullopt;
  std::string_view rest =
      status.substr(key + std::string_view("\"exit-code\"").size());
  size_t colon = rest.find(':');
  if (colon == std::string_view::npos) return std::nullopt;
  rest.remove_prefix(colon + 1);
  rest = absl::StripLeadingAsciiWhitespace(rest);
  size_t digits = 0;
  while (digits < rest.size() && absl::ascii_isdigit(rest[digits])) ++digits;
  int code = 0;
  if (!absl::SimpleAtoi(rest.substr(0, digits), &code)) return std::nullopt;
  return code;
}

class LaneSandboxGuestTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(host_, syscalls::mkdtemp("/tmp/lane_host.XXXXXX"));
    // The launcher is to find its runfiles where the test puts them.
    ASSERT_EQ(unsetenv("RUNFILES_DIR"), 0);
    ASSERT_EQ(unsetenv("RUNFILES_MANIFEST_FILE"), 0);
    for (std::string_view dir : std::initializer_list<std::string_view>{
             "/usr/bin", "/etc", "/proc", "/dev", "/tmp", "/run", "/cov",
             kCache, kDiskCache, kBazelisk, kSlots, "/home/.ssh", kLane,
             kOtherLane}) {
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
    ASSERT_THAT(WriteFile(Outside("/etc/host_conf"), "etc", kDataMode), IsOk());
    ASSERT_THAT(WriteFile(Outside(absl::StrCat(kDiskCache, "/from_host")),
                          "disk", kDataMode),
                IsOk());
    ASSERT_THAT(WriteFile(Outside(absl::StrCat(kBazelisk, "/from_host")),
                          "download", kDataMode),
                IsOk());
    ASSERT_THAT(WriteFile(Outside(absl::StrCat(kSlots, "/from_host")), "slot",
                          kDataMode),
                IsOk());
    ASSERT_THAT(WriteFile(Outside("/tmp/host_only"), "host", kDataMode),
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
    std::vector<std::string> argv = {std::string(kLauncher),
                                     absl::StrCat("--bwrap=", kBwrap),
                                     absl::StrCat("--lane=", kLane),
                                     absl::StrCat("--home=", kHome),
                                     absl::StrCat("--bazel_cache=", kCache),
                                     absl::StrCat("--gate_slots=", kSlots)};
    argv.insert(argv.end(), extra.begin(), extra.end());
    argv.emplace_back("--");
    argv.insert(argv.end(), command.begin(), command.end());
    return argv;
  }

  // `status`: the launcher is given the descriptor of bubblewrap's status
  // stream (`--json_status_fd`), which the outcome then holds.
  absl::StatusOr<Outcome> Run(const std::vector<std::string> &command,
                              const std::vector<std::string> &extra = {},
                              bool status = false) {
    StartOptions options;
    if (status) options.status_fd = kStatusFd;
    ASSIGN_OR_RETURN(Started started,
                     Start(host_, Argv(command, extra), options));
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

// The host's root is read-only: the main checkout and another lane are
// visible, not writable (EROFS), and so are /usr and /etc. The lane is the one
// checkout that is writable.
TEST_F(LaneSandboxGuestTest, TheMainCheckoutAndAnotherLaneAreNotWritable) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> lines,
                       Probe({"read", absl::StrCat(kMain, "/AGENTS.md")}));
  EXPECT_THAT(lines, ElementsAre("main"));
  for (std::string_view path :
       {"/main/made_inside", "/main/lanes/lane-2/made_inside",
        "/main/lanes/made_inside", "/usr/made_inside", "/etc/made_inside",
        "/made_inside"}) {
    SCOPED_TRACE(path);
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> written,
                         Probe({"write", std::string(path)}));
    EXPECT_THAT(written, ElementsAre(absl::StrCat("write ", EROFS)));
    EXPECT_THAT(syscalls::stat(Outside(path)), Not(IsOk()));
  }
  // The files that were there are the host's own, unchanged.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> other,
                       Probe({"read", absl::StrCat(kOtherLane, "/AGENTS.md")}));
  EXPECT_THAT(other, ElementsAre("other"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> etc,
                       Probe({"read", "/etc/host_conf"}));
  EXPECT_THAT(etc, ElementsAre("etc"));
}

// A writable mount of its own below the host's root (like /var or /run on a
// real host) is read-only in the lane too: the root bind is recursive, and
// bubblewrap remounts every submount it carries read-only.
TEST_F(LaneSandboxGuestTest, AWritableSubmountOfTheHostRootIsReadOnly) {
  ASSERT_THAT(MakeDirectories(Outside("/var")), IsOk());
  StartOptions options;
  options.setup = [host = host_]() -> absl::Status {
    RETURN_IF_ERROR(backing::Mount("tmpfs", absl::StrCat(host, "/var"), "tmpfs",
                                   0, nullptr));
    RETURN_IF_ERROR(MakeDirectories(absl::StrCat(host, "/var/lib")));
    return WriteFile(absl::StrCat(host, "/var/lib/from_host"), "var",
                     kDataMode);
  };
  std::vector<std::string> command = {std::string(kProbe), "read",
                                      "/var/lib/from_host"};
  ASSERT_OK_AND_ASSIGN(Started seen, Start(host_, Argv(command), options));
  ASSERT_OK_AND_ASSIGN(Outcome read, Finish(std::move(seen)));
  EXPECT_EQ(read.output, "var") << read.output;
  for (std::string_view path : {"/var/made_inside", "/var/lib/made_inside"}) {
    SCOPED_TRACE(path);
    command = {std::string(kProbe), "write", std::string(path)};
    ASSERT_OK_AND_ASSIGN(Started started, Start(host_, Argv(command), options));
    ASSERT_OK_AND_ASSIGN(Outcome outcome, Finish(std::move(started)));
    EXPECT_EQ(outcome.output, absl::StrCat("write ", EROFS, "\n"))
        << outcome.output;
  }
}

// Below HOME the host's files are not read-only but absent: HOME is an empty
// tmpfs (the main checkout of a real host is ~/Sources/dircachefs).
TEST_F(LaneSandboxGuestTest, WhatIsBelowHomeIsHiddenNotJustReadOnly) {
  ASSERT_THAT(MakeDirectories(Outside("/home/checkout")), IsOk());
  ASSERT_THAT(WriteFile(Outside("/home/checkout/AGENTS.md"), "main", kDataMode),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> lines,
      Probe({"exists", "/home/checkout/AGENTS.md", "/home/.ssh/id_ed25519",
             std::string(kHome), std::string(kLane)}));
  EXPECT_THAT(lines, ElementsAre("/home/checkout/AGENTS.md no",
                                 "/home/.ssh/id_ed25519 no", "/home yes",
                                 absl::StrCat(kLane, " yes")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> written,
                       Probe({"write", "/home/checkout/made_inside"}));
  EXPECT_THAT(written, ElementsAre(absl::StrCat("write ", ENOENT)));
}

TEST_F(LaneSandboxGuestTest, HomeShowsTheCachesAndNothingElse) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> home,
                       Probe({"list", std::string(kHome)}));
  EXPECT_THAT(home, ElementsAre(".cache"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> cache,
                       Probe({"list", absl::StrCat(kHome, "/.cache")}));
  EXPECT_THAT(cache,
              UnorderedElementsAre("bazel", "bazel-disk-cache", "bazelisk"));
}

TEST_F(LaneSandboxGuestTest, TheLaneIsWritableAndSeenFromOutside) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> lines,
                       Probe({"write", absl::StrCat(kLane, "/made_inside")}));
  EXPECT_THAT(lines, ElementsAre("write ok"));
  EXPECT_THAT(syscalls::stat(Outside(absl::StrCat(kLane, "/made_inside"))),
              IsOk());
}

// A checkout below HOME is deliberately shown read-only, with its lane bound
// over it. Git must reach its write and fail on the mount, not on a missing
// program, identity, repository or transport.
TEST_F(LaneSandboxGuestTest,
       ReadOnlyCheckoutContainsAWritableLaneAndGitRefuses) {
  ASSERT_OK_AND_ASSIGN(
      std::string archive,
      testonly::ReadFileToString("/test/data/lane_sandbox_git.tar"));
  ASSERT_THAT(WriteFile(Outside("/tmp/git.tar"), archive, kDataMode), IsOk());
  ASSERT_OK_AND_ASSIGN(Started extracting,
                       Start(host_, {"/usr/bin/busybox", "tar", "-xf",
                                     "/tmp/git.tar", "-C", "/"}));
  ASSERT_OK_AND_ASSIGN(Outcome unpacked, Finish(std::move(extracting)));
  ASSERT_EQ(unpacked.exit_status, 0) << unpacked.output;
  std::string checkout = "/home/checkout";
  std::string lane = checkout + "/lanes/lane-1";
  std::string output = "/home/output";
  ASSERT_THAT(MakeDirectories(Outside(lane)), IsOk());
  ASSERT_THAT(MakeDirectories(Outside(output)), IsOk());
  ASSERT_THAT(WriteFile(Outside(checkout + "/file"), "main", kDataMode),
              IsOk());
  ASSERT_THAT(WriteFile(Outside(output + "/file"), "output", kDataMode),
              IsOk());
  std::vector<std::string> git = {"/usr/bin/git",
                                  "-c",
                                  "user.name=Sandbox Test",
                                  "-c",
                                  "user.email=sandbox@example.invalid",
                                  "-C",
                                  checkout};
  for (const std::vector<std::string> &args :
       {std::vector<std::string>{"init"},
        std::vector<std::string>{"add", "file"},
        std::vector<std::string>{"commit", "-m", "initial"}}) {
    std::vector<std::string> command = git;
    command.insert(command.end(), args.begin(), args.end());
    ASSERT_OK_AND_ASSIGN(Started started, Start(host_, command));
    ASSERT_OK_AND_ASSIGN(Outcome setup, Finish(std::move(started)));
    ASSERT_EQ(setup.exit_status, 0) << setup.output;
  }
  std::vector<std::string> flags = {"--ro_dirs=" + checkout,
                                    "--rw_dirs=" + output, "--lane=" + lane};
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> read,
                       Probe({"read", checkout + "/file"}, flags));
  EXPECT_THAT(read, ElementsAre("main"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> refused,
                       Probe({"write", checkout + "/file"}, flags));
  EXPECT_THAT(refused, ElementsAre(absl::StrCat("write ", EROFS)));
  for (const std::string &path : {lane + "/made_inside", output + "/file"}) {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> written,
                         Probe({"write", path}, flags));
    EXPECT_THAT(written, ElementsAre("write ok"));
    EXPECT_THAT(syscalls::stat(Outside(path)), IsOk());
  }
  for (const std::vector<std::string> &args :
       {std::vector<std::string>{"commit", "--allow-empty", "-m", "refused"},
        std::vector<std::string>{"fetch", ".", "HEAD"}}) {
    std::vector<std::string> command = git;
    command.insert(command.end(), args.begin(), args.end());
    ASSERT_OK_AND_ASSIGN(Outcome outcome, Run(command, flags));
    EXPECT_NE(outcome.exit_status, 0) << outcome.output;
    EXPECT_THAT(outcome.output, HasSubstr("Read-only file system"));
  }
}

// The flags foreman.py gives the launcher for a run's CLIs
// (foreman.lane_sandbox_flags), written at build time for this fixture's paths
// (testonly/foreman_sandbox_flags.py): HOME /home, the main checkout below it,
// the lane in its lanes/, the run's output. With them a worker cannot write the
// main checkout, its .git or another lane (EROFS), and writes its lane, the
// run's output and every directory foreman binds for the CLIs, and it has
// /dev/kvm. The guest has no KVM, so the test makes a character device node of
// that name: the launcher binds it and the worker opens it, which is all
// `--devices` decides (the real open is lane_acceptance's kvm check, on the
// host).
TEST_F(LaneSandboxGuestTest, ForemansFlagsMakeMainReadOnlyAndTheLaneWritable) {
  ASSERT_OK_AND_ASSIGN(
      std::string text,
      testonly::ReadFileToString("/test/data/foreman_sandbox_flags.txt"));
  std::vector<std::string> flags =
      absl::StrSplit(text, '\n', absl::SkipEmpty());
  ASSERT_THAT(flags, Contains(absl::StrCat("--devices=", kKvmDevice)));
  ASSERT_THAT(
      syscalls::mknodat(DirFd::Cwd(), kKvmDevice, S_IFCHR | kPrivateMode,
                        makedev(kZeroMajor, kZeroMinor)),
      IsOk());
  absl::Cleanup remove_kvm = [] { (void)syscalls::unlink(kKvmDevice); };
  std::vector<std::string> writable;
  // The files foreman binds read-only (claude's, git's config).
  std::vector<std::string> files;
  for (const std::string &flag : flags) {
    for (std::string_view list :
         {"--ro_dirs=", "--rw_dirs=", "--credential_files="}) {
      if (!absl::StartsWith(flag, list)) continue;
      for (std::string_view path :
           absl::StrSplit(std::string_view(flag).substr(list.size()), ',')) {
        if (list == "--credential_files=") {
          // SetUp made claude's; the others are made here.
          if (path != credential_) {
            ASSERT_THAT(WriteFile(Outside(path), "{}", kDataMode), IsOk());
          }
          files.emplace_back(path);
          continue;
        }
        ASSERT_THAT(MakeDirectories(Outside(path)), IsOk());
        if (list == "--rw_dirs=") writable.emplace_back(path);
      }
    }
  }
  ASSERT_THAT(files, Contains(credential_));
  std::string checkout = "/home/checkout";
  std::string lane = checkout + "/lanes/lane-1";
  ASSERT_THAT(flags, Contains("--lane=" + lane));
  ASSERT_THAT(writable, Contains("/home/output"));
  for (std::string_view dir : {"/.git", "/lanes/lane-1", "/lanes/lane-2"}) {
    ASSERT_THAT(MakeDirectories(Outside(absl::StrCat(checkout, dir))), IsOk());
  }
  ASSERT_THAT(WriteFile(Outside(checkout + "/AGENTS.md"), "main", kDataMode),
              IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> read,
                       Probe({"read", checkout + "/AGENTS.md"}, flags));
  EXPECT_THAT(read, ElementsAre("main"));
  std::vector<std::string> refused_paths = {
      checkout + "/made_inside", checkout + "/.git/made_inside",
      checkout + "/lanes/lane-2/made_inside", checkout + "/lanes/made_inside"};
  refused_paths.insert(refused_paths.end(), files.begin(), files.end());
  for (const std::string &path : refused_paths) {
    SCOPED_TRACE(path);
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> refused,
                         Probe({"write", path}, flags));
    EXPECT_THAT(refused, ElementsAre(absl::StrCat("write ", EROFS)));
  }
  // The statvfs proof against real read-only and read-write mounts.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> ro_mount,
                       Probe({"statvfs", checkout}, flags));
  EXPECT_THAT(ro_mount, ElementsAre("statvfs ro"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> rw_mount,
                       Probe({"statvfs", lane}, flags));
  EXPECT_THAT(rw_mount, ElementsAre("statvfs rw"));

  writable.push_back(lane);
  for (const std::string &dir : writable) {
    SCOPED_TRACE(dir);
    std::string path = dir + "/made_inside";
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> written,
                         Probe({"write", path}, flags));
    EXPECT_THAT(written, ElementsAre("write ok"));
    EXPECT_THAT(syscalls::stat(Outside(path)), IsOk());
  }

  // Deploy note, item 7 (the spool):
  // foreman binds no part of the spool, so with its own flags HOME's tmpfs
  // hides the host's. A payload that makes answers/ (or work/) and writes a
  // forged record there writes into that tmpfs ("write ok": the write did
  // happen), and nothing reaches the host's spool. A read-only bind of
  // answers/ is the foreman's profile of the note's section 4, not built.
  constexpr std::string_view kSpool = "/home/.cache/dcfs/merge-spool";
  for (std::string_view dir : {"/incoming", "/work", "/answers"}) {
    ASSERT_THAT(MakeDirectories(Outside(absl::StrCat(kSpool, dir))), IsOk());
  }
  for (std::string_view dir : {"/answers", "/work"}) {
    SCOPED_TRACE(dir);
    std::string path = absl::StrCat(kSpool, dir, "/forged.json");
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> forged,
                         Probe({"make-and-write", path}, flags));
    EXPECT_THAT(forged, ElementsAre("write ok"));
    EXPECT_THAT(syscalls::stat(Outside(path)), Not(IsOk()));
  }
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> briefs,
      Probe({"write", "/home/.cache/dcfs/foreman-prompts/made_inside"}, flags));
  EXPECT_THAT(briefs, ElementsAre(absl::StrCat("write ", EROFS)));

  // The device foreman lists is in the sandbox and opens; binding it made no
  // path writable (the writes above still get EROFS).
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> kvm_seen,
                       Probe({"exists", kKvmDevice}, flags));
  EXPECT_THAT(kvm_seen, ElementsAre(absl::StrCat(kKvmDevice, " yes")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> kvm_opened,
                       Probe({"open", kKvmDevice}, flags));
  EXPECT_THAT(kvm_opened, ElementsAre(absl::StrCat("open ok chr ", kZeroMajor,
                                                   ":", kZeroMinor)));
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

// The disk cache (--disk_cache in .bazelrc) is written by a nested Bazel and
// shared; the bazelisk download is read, never written.
TEST_F(LaneSandboxGuestTest, TheDiskCacheIsWritableAndBazeliskIsReadOnly) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> disk,
                       Probe({"read", absl::StrCat(kDiskCache, "/from_host")}));
  EXPECT_THAT(disk, ElementsAre("disk"));
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> made,
      Probe({"write", absl::StrCat(kDiskCache, "/made_inside")}));
  EXPECT_THAT(made, ElementsAre("write ok"));
  EXPECT_THAT(syscalls::stat(Outside(absl::StrCat(kDiskCache, "/made_inside"))),
              IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> download,
                       Probe({"read", absl::StrCat(kBazelisk, "/from_host")}));
  EXPECT_THAT(download, ElementsAre("download"));
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> refused,
      Probe({"write", absl::StrCat(kBazelisk, "/made_inside")}));
  EXPECT_THAT(refused, ElementsAre(absl::StrCat("write ", EROFS)));
  EXPECT_THAT(syscalls::stat(Outside(absl::StrCat(kBazelisk, "/made_inside"))),
              Not(IsOk()));
}

// Neither is required: a host without them starts a lane, and the lane has
// neither (the disk cache is performance only; the launcher binds what exists).
TEST_F(LaneSandboxGuestTest, ALaneStartsWithoutADiskCacheOrABazeliskDownload) {
  testonly::RemoveAll(Outside(kDiskCache));
  testonly::RemoveAll(Outside(kBazelisk));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> cache,
                       Probe({"list", absl::StrCat(kHome, "/.cache")}));
  EXPECT_THAT(cache, ElementsAre("bazel"));
}

TEST_F(LaneSandboxGuestTest, UsrIsReadOnly) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> lines,
                       Probe({"write", "/usr/made_inside"}));
  EXPECT_THAT(lines, ElementsAre(absl::StrCat("write ", EROFS)));
}

// The lane runs the host's tools: PATH is the host's /usr/bin and /bin, shown
// by the root bind.
TEST_F(LaneSandboxGuestTest, ThePathFindsTheHostsTools) {
  ASSERT_OK_AND_ASSIGN(Outcome outcome, Run({"true"}));
  EXPECT_EQ(outcome.exit_status, 0) << outcome.output;
  ASSERT_OK_AND_ASSIGN(Outcome failed, Run({"false"}));
  EXPECT_EQ(failed.exit_status, 1) << failed.output;
}

// --- Host services ----------------------------------------------------------

// Listens on a Unix stream socket at `path`, as a host service (Docker, D-Bus,
// systemd) does; the descriptor is closed with the returned cleanup.
absl::StatusOr<int> ListenAt(const std::string &path) {
  struct sockaddr_un address = {};
  if (path.size() >= sizeof(address.sun_path)) {
    return absl::InvalidArgumentError("socket path too long");
  }
  address.sun_family = AF_UNIX;
  path.copy(address.sun_path, path.size());
  int sock = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (sock < 0) return dcfs::ErrnoToStatus(errno, "socket");
  if (::bind(sock, reinterpret_cast<struct sockaddr *>(&address),
             sizeof(address)) != 0 ||
      ::listen(sock, 1) != 0) {
    int error = errno;
    ::close(sock);
    return dcfs::ErrnoToStatus(error, "bind/listen");
  }
  return sock;
}

// F663: a sandbox must not reach the host's control sockets. The host root is
// read-only, but a read-only socket file still connects, so each is hidden:
// /run shows nothing of the host's but the resolver's stub file. The sockets
// are the ones probed on 2026-11-07 (Docker, the system and the user D-Bus,
// systemd, snapd, the screen session, gpg-agent). /var/run is /run.
TEST_F(LaneSandboxGuestTest, TheHostsControlSocketsAreNotReachable) {
  ASSERT_THAT(MakeDirectories(Outside("/var")), IsOk());
  ASSERT_THAT(syscalls::symlink("/run", Outside("/var/run")), IsOk());
  std::vector<int> sockets;
  absl::Cleanup close_all = [&sockets] {
    for (int sock : sockets) ::close(sock);
  };
  for (std::string_view socket :
       {"/run/docker.sock", "/run/dbus/system_bus_socket",
        "/run/systemd/private", "/run/snapd.socket",
        "/run/lxd-installer.socket", "/run/screen/S-russ/3130.pts-1.host",
        "/run/user/1000/bus", "/run/user/1000/gnupg/S.gpg-agent"}) {
    ASSERT_THAT(MakeDirectories(Outside(socket.substr(0, socket.rfind('/')))),
                IsOk());
    ASSERT_OK_AND_ASSIGN(int sock, ListenAt(Outside(socket)));
    sockets.push_back(sock);
    // A control: the host's own process reaches it.
    int host = ::socket(AF_UNIX, SOCK_STREAM, 0);
    ASSERT_GE(host, 0);
    struct sockaddr_un address = {};
    address.sun_family = AF_UNIX;
    Outside(socket).copy(address.sun_path, sizeof(address.sun_path) - 1);
    EXPECT_EQ(::connect(host, reinterpret_cast<struct sockaddr *>(&address),
                        sizeof(address)),
              0)
        << socket;
    ::close(host);
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> inside,
                         Probe({"connect", std::string(socket)}));
    EXPECT_THAT(inside, ElementsAre(absl::StrCat("connect ", ENOENT)))
        << socket;
  }
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> through_link,
                       Probe({"connect", "/var/run/docker.sock"}));
  EXPECT_THAT(through_link, ElementsAre(absl::StrCat("connect ", ENOENT)));
}

// The resolver's stub file is what /etc/resolv.conf links to on the host, so
// it stays, read-only; the rest of /run does not.
TEST_F(LaneSandboxGuestTest, TheResolversStubFileStaysInRun) {
  ASSERT_THAT(MakeDirectories(Outside("/run/systemd/resolve")), IsOk());
  ASSERT_THAT(WriteFile(Outside("/run/systemd/resolve/stub-resolv.conf"),
                        "nameserver 127.0.0.53\n", kDataMode),
              IsOk());
  ASSERT_THAT(WriteFile(Outside("/run/systemd/resolve/other"), "x", kDataMode),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> lines,
      Probe({"read", "/run/systemd/resolve/stub-resolv.conf"}));
  EXPECT_THAT(lines, ElementsAre("nameserver 127.0.0.53"));
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> written,
      Probe({"write", "/run/systemd/resolve/stub-resolv.conf"}));
  EXPECT_THAT(written, ElementsAre(absl::StrCat("write ", EROFS)));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> hidden,
                       Probe({"exists", "/run/systemd/resolve/other"}));
  EXPECT_THAT(hidden, ElementsAre("/run/systemd/resolve/other no"));
}

// --- /tmp, the PID namespace, the gate slots ------------------------------

// A file made in the lane's /tmp is not the host's, and the host's /tmp is not
// the lane's.
TEST_F(LaneSandboxGuestTest, TmpIsPrivate) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before,
                       Probe({"exists", "/tmp/host_only"}));
  EXPECT_THAT(before, ElementsAre("/tmp/host_only no"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> made,
                       Probe({"write", "/tmp/made_inside"}));
  EXPECT_THAT(made, ElementsAre("write ok"));
  EXPECT_THAT(syscalls::stat(Outside("/tmp/made_inside")), Not(IsOk()));
  EXPECT_THAT(syscalls::stat(Outside("/tmp/host_only")), IsOk());
}

// The lane's /proc lists the processes of its own PID namespace: bubblewrap's
// init (1) and the command (2) (docs/plan/notes/lane-sandbox-2026-10-27.md,
// section 4), and none of the guest's.
TEST_F(LaneSandboxGuestTest, ThePidNamespaceShowsOnlyTheLanesOwnProcesses) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> proc, Probe({"list", "/proc"}));
  std::vector<std::string> pids;
  for (const std::string &name : proc) {
    if (absl::c_all_of(name, absl::ascii_isdigit)) pids.push_back(name);
  }
  EXPECT_THAT(pids, UnorderedElementsAre("1", "2"));
  // The test's own process is in the guest's namespace, not in the lane's.
  std::string test_proc = absl::StrCat("/proc/", syscalls::getpid());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> own,
                       Probe({"exists", test_proc}));
  EXPECT_THAT(own, ElementsAre(absl::StrCat(test_proc, " no")));
}

// The slots directory is the host's own, shared in both directions: the gate in
// the lane sees the slots the host's gates hold, and the host's see the lane's.
// It is below /tmp, which is private, and is bound after it.
TEST_F(LaneSandboxGuestTest, TheGateSlotsAreTheHostsOwnInBothDirections) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> seen,
                       Probe({"read", absl::StrCat(kSlots, "/from_host")}));
  EXPECT_THAT(seen, ElementsAre("slot"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> made,
                       Probe({"write", absl::StrCat(kSlots, "/made_inside")}));
  EXPECT_THAT(made, ElementsAre("write ok"));
  EXPECT_THAT(syscalls::stat(Outside(absl::StrCat(kSlots, "/made_inside"))),
              IsOk());
}

// Without --gate_slots the gate's own directory is the one: the launcher needs
// it to exist.
TEST_F(LaneSandboxGuestTest, TheDefaultGateSlotsDirectoryIsTheGatesOwn) {
  ASSERT_THAT(MakeDirectories(Outside(kDefaultSlots)), IsOk());
  ASSERT_THAT(WriteFile(Outside(absl::StrCat(kDefaultSlots, "/held")), "pid",
                        kDataMode),
              IsOk());
  std::vector<std::string> argv =
      Argv({std::string(kProbe), "read", absl::StrCat(kDefaultSlots, "/held")});
  std::erase(argv, absl::StrCat("--gate_slots=", kSlots));
  ASSERT_OK_AND_ASSIGN(Started started, Start(host_, argv));
  ASSERT_OK_AND_ASSIGN(Outcome outcome, Finish(std::move(started)));
  EXPECT_EQ(outcome.exit_status, 0) << outcome.output;
  EXPECT_EQ(outcome.output, "pid");
}

// A lane is not started without the host's slots: its /tmp would be its own and
// its gate would count slots apart from the host's (F309).
TEST_F(LaneSandboxGuestTest, ALaneWithoutTheGateSlotsDirectoryIsNotStarted) {
  std::vector<std::string> argv =
      Argv({"/usr/bin/touch", "/ran_on_the_host"},
           {absl::StrCat("--gate_slots=", "/tmp/no_such_slots")});
  ASSERT_OK_AND_ASSIGN(Started started, Start(host_, argv));
  ASSERT_OK_AND_ASSIGN(Outcome outcome, Finish(std::move(started)));
  EXPECT_EQ(outcome.exit_status, 125) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr("--gate_slots"));
  EXPECT_THAT(outcome.output, HasSubstr("/tmp/no_such_slots"));
  EXPECT_THAT(outcome.output,
              HasSubstr("docs/rules/process/fail-no-answer.md"));
  EXPECT_THAT(syscalls::stat(Outside("/ran_on_the_host")), Not(IsOk()));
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
  // A passed mark does not change it: bubblewrap sets the --setenv options in
  // order, and the launcher's own is the last.
  ASSERT_EQ(setenv("DCFS_IN_LANE_SANDBOX", "0", 1), 0);
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> env,
      Probe({"env"},
            {"--pass_env=LANE_SANDBOX_GUEST_PASS,DCFS_IN_LANE_SANDBOX"}));
  std::set<std::string> names;
  for (const std::string &line : env) {
    names.insert(line.substr(0, line.find('=')));
  }
  // PWD is bubblewrap's own, set to the --chdir directory (docs/plan/notes/
  // lane-sandbox-2026-10-27.md, the "environment" row; the PWD= check below
  // shows the value). DCFS_IN_LANE_SANDBOX is the launcher's mark.
  EXPECT_THAT(
      names, UnorderedElementsAre("HOME", "PATH", "PWD", "DCFS_IN_LANE_SANDBOX",
                                  "LANE_SANDBOX_GUEST_PASS"));
  EXPECT_THAT(env, Contains("DCFS_IN_LANE_SANDBOX=1"));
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

// --- The status stream (bwrap.xml of bubblewrap 0.12.0, --json-status-fd) ---

TEST_F(LaneSandboxGuestTest, ThePayloadsExitCodeFollowsItsChildPid) {
  for (int code : {0, 1}) {
    SCOPED_TRACE(code);
    ASSERT_OK_AND_ASSIGN(
        Outcome outcome,
        Run({code == 0 ? "/usr/bin/true" : "/usr/bin/false"},
            {absl::StrCat("--json_status_fd=", kStatusFd)}, /*status=*/true));
    EXPECT_EQ(outcome.exit_status, code) << outcome.output;
    size_t child = outcome.status.find("\"child-pid\"");
    size_t exit = outcome.status.find("\"exit-code\"");
    ASSERT_NE(child, std::string::npos) << outcome.status;
    ASSERT_NE(exit, std::string::npos) << outcome.status;
    EXPECT_LT(child, exit);
    EXPECT_EQ(ExitCodeIn(outcome.status), code) << outcome.status;
  }
}

// A bubblewrap that fails to set up exits 1 as a payload's 1 does. Observed
// with the pinned 0.12.0: the stream of a mount that cannot be made already
// holds the `child-pid` object (bubblewrap writes it when it has forked the
// process that does the mounts, before the mounts), and never an `exit-code`
// object, which is the payload's own. So "the payload ran and exited with N"
// is an `exit-code` object, and its absence at the end of the stream is a
// bubblewrap that failed at setup or was killed.
TEST_F(LaneSandboxGuestTest, ASetupBubblewrapCannotDoHasNoExitCode) {
  // The directory of a process of the guest: it exists in the host root's
  // /proc, so the launcher accepts it as the lane, but the sandbox's new
  // procfs shows only the processes of its own PID namespace, and bubblewrap
  // cannot make the lane's mount point in it.
  std::string lane = absl::StrCat("/proc/", syscalls::getpid());
  ASSERT_OK_AND_ASSIGN(Outcome outcome,
                       Run({"/usr/bin/true"},
                           {absl::StrCat("--lane=", lane),
                            absl::StrCat("--json_status_fd=", kStatusFd)},
                           /*status=*/true));
  EXPECT_EQ(outcome.exit_status, 1) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr("bwrap:"));
  EXPECT_THAT(outcome.status, HasSubstr("\"child-pid\"")) << outcome.status;
  EXPECT_THAT(outcome.status, Not(HasSubstr("exit-code"))) << outcome.status;
  EXPECT_EQ(ExitCodeIn(outcome.status), std::nullopt);
}

// The launcher refuses a lane that does not exist before bubblewrap starts:
// 125, and nothing is written to the stream.
TEST_F(LaneSandboxGuestTest, ALaneThatDoesNotExistIsRefusedWithNoStatus) {
  ASSERT_OK_AND_ASSIGN(Outcome outcome,
                       Run({"/usr/bin/true"},
                           {"--lane=/main/lanes/missing",
                            absl::StrCat("--json_status_fd=", kStatusFd)},
                           /*status=*/true));
  EXPECT_EQ(outcome.exit_status, 125) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr("does not exist"));
  EXPECT_EQ(outcome.status, "");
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

// --- An ordinary user -----------------------------------------------------

// The user the lane runs as on a real host (not root); ids that no file of the
// guest has.
constexpr uid_t kUser = 4711;
constexpr gid_t kGroup = 4712;
constexpr mode_t kSearchableMode = 0755;

// The value of `key` (`Uid`, `CapEff`) in a /proc/PID/status, tabs and all
// (proc_pid_status(5)), or "" if there is none.
std::string StatusField(std::string_view status, std::string_view key) {
  for (std::string_view line : absl::StrSplit(status, '\n')) {
    if (absl::ConsumePrefix(&line, absl::StrCat(key, ":"))) {
      return std::string(absl::StripAsciiWhitespace(line));
    }
  }
  return "";
}

constexpr std::string_view kNoCapabilities = "0000000000000000";

// What an ordinary user has: its ids four times, no supplementary group, and
// no capability in any set but the bounding set, which only limits what
// execve can grant.
void ExpectOrdinaryCredentials(std::string_view status) {
  const std::string uid =
      absl::StrCat(kUser, "\t", kUser, "\t", kUser, "\t", kUser);
  const std::string gid =
      absl::StrCat(kGroup, "\t", kGroup, "\t", kGroup, "\t", kGroup);
  EXPECT_EQ(StatusField(status, "Uid"), uid) << status;
  EXPECT_EQ(StatusField(status, "Gid"), gid) << status;
  EXPECT_EQ(StatusField(status, "Groups"), "") << status;
  for (std::string_view set : {"CapInh", "CapPrm", "CapEff", "CapAmb"}) {
    EXPECT_EQ(StatusField(status, set), kNoCapabilities) << set << status;
  }
}

class LaneSandboxOrdinaryUserGuestTest : public LaneSandboxGuestTest {
 protected:
  // The host root is searchable by the user, and the lane is the user's: the
  // one directory of the host the lane writes (the programs are 0755 already).
  void SetUp() override {
    LaneSandboxGuestTest::SetUp();
    if (HasFatalFailure()) return;
    ASSERT_THAT(syscalls::chmod(host_, kSearchableMode), IsOk());
    ASSERT_THAT(
        syscalls::fchownat(DirFd::Cwd(), Outside(kLane), kUser, kGroup, 0),
        IsOk());
  }

  // The run as the ordinary user, the probe being the program that drops to it.
  static StartOptions Options() {
    StartOptions options;
    options.run_as = testonly::RunAs{
        .uid = kUser, .gid = kGroup, .program = std::string(kProbe)};
    return options;
  }
};

// The launcher starts as an ordinary user: the state the probe's `runas`
// leaves at its exec (setgroups, setresgid, setresuid, in that order,
// testonly/lane_sandbox_probe.cc), which the launcher passes to bubblewrap
// unchanged (it makes no id or capability call, lane_sandbox.cc).
TEST_F(LaneSandboxOrdinaryUserGuestTest, TheLauncherStartsAsAnOrdinaryUser) {
  ASSERT_OK_AND_ASSIGN(
      Started started,
      Start(host_, {std::string(kProbe), "read", "/proc/self/status"},
            Options()));
  ASSERT_OK_AND_ASSIGN(Outcome outcome, Finish(std::move(started)));
  ASSERT_EQ(outcome.exit_status, 0) << outcome.output;
  ExpectOrdinaryCredentials(outcome.output);
  // bubblewrap sets the bit itself (prctl(PR_SET_NO_NEW_PRIVS) in the pinned
  // Alpine bubblewrap-static, third_party/alpine), so the launcher does not.
  EXPECT_EQ(StatusField(outcome.output, "NoNewPrivs"), "0");
}

// The namespace is made by an ordinary user: seen from the guest's root, in
// the initial user namespace, the processes of the sandbox are the user's and
// hold no capability, and the user's id inside maps to the user's id outside
// (field two of uid_map is relative to the reader when it is in another
// namespace, user_namespaces(7)).
TEST_F(LaneSandboxOrdinaryUserGuestTest, TheNamespaceIsMadeByTheOrdinaryUser) {
  ASSERT_OK_AND_ASSIGN(
      Started started,
      Start(host_, Argv({std::string(kProbe), "daemon"}), Options()));
  const pid_t launcher = started.pid;
  absl::Cleanup stop = [&] {
    syscalls::kill(launcher, SIGKILL).IgnoreError();
    syscalls::waitpid(launcher, nullptr, 0).status().IgnoreError();
  };
  ASSERT_OK_AND_ASSIGN(pid_t daemon, testonly::WaitForDaemon(started));

  // bubblewrap itself, which is the launcher's pid, outside every sandbox
  // namespace: an ordinary user's process, with no capability.
  ASSERT_OK_AND_ASSIGN(
      std::string bwrap,
      testonly::ReadFileToString(absl::StrCat("/proc/", launcher, "/status")));
  ExpectOrdinaryCredentials(bwrap);
  EXPECT_EQ(StatusField(bwrap, "NoNewPrivs"), "1") << bwrap;
  ASSERT_OK_AND_ASSIGN(
      std::string bwrap_map,
      testonly::ReadFileToString(absl::StrCat("/proc/", launcher, "/uid_map")));
  // The initial namespace's dummy map (user_namespaces(7)): it has not made
  // itself the root of a namespace.
  EXPECT_EQ(absl::StrJoin(absl::StrSplit(bwrap_map, absl::ByAnyChar(" \n"),
                                         absl::SkipEmpty()),
                          " "),
            "0 0 4294967295");

  // The daemon, in the sandbox's innermost user namespace.
  ASSERT_OK_AND_ASSIGN(
      std::string status,
      testonly::ReadFileToString(absl::StrCat("/proc/", daemon, "/status")));
  ExpectOrdinaryCredentials(status);
  for (const auto &[file, id] : std::vector<std::pair<std::string, int>>{
           {"uid_map", kUser}, {"gid_map", kGroup}}) {
    ASSERT_OK_AND_ASSIGN(
        std::string map,
        testonly::ReadFileToString(absl::StrCat("/proc/", daemon, "/", file)));
    EXPECT_EQ(absl::StrJoin(absl::StrSplit(map, absl::ByAnyChar(" \n"),
                                           absl::SkipEmpty()),
                            " "),
              absl::StrCat(id, " ", id, " 1"))
        << file;
  }
}

// --- Killing the launcher ends everything inside --------------------------

TEST_F(LaneSandboxGuestTest, SigkillOfTheLauncherEndsEveryProcessInsideAnyway) {
  ASSERT_OK_AND_ASSIGN(Started started,
                       Start(host_, Argv({std::string(kProbe), "daemon"})));
  testonly::ExpectSigkillOfTheLauncherEndsEveryProcessInside(
      std::move(started));
}

// A wrapped stop is a hard kill (deploy note, item 11): foreman's stop
// sends SIGTERM to the launcher, which is bubblewrap's monitor, and the payload
// is in the namespace below it, so it never sees SIGTERM; it is killed when the
// monitor dies. A CLI that flushes its transcript on SIGTERM loses the flush.
// The marker is a file of the lane (writable, and seen from outside).
TEST_F(LaneSandboxGuestTest,
       SigtermOfTheLauncherIsAHardKillThePayloadNeverHears) {
  std::string ran_marker = absl::StrCat(kLane, "/ran");
  std::string term_marker = absl::StrCat(kLane, "/term_seen");
  ASSERT_OK_AND_ASSIGN(Started started,
                       Start(host_, Argv({std::string(kProbe), "catch-term",
                                          ran_marker, term_marker})));
  testonly::ExpectSigtermOfTheLauncherIsAHardKillOfThePayload(
      std::move(started), Outside(ran_marker), Outside(term_marker));
}

// The control: given the signal itself the payload runs its handler, so the
// test above shows the payload was not told, not that it cannot be.
TEST_F(LaneSandboxGuestTest, ThePayloadThatIsGivenSigtermItselfRunsItsHandler) {
  std::string ran_marker = absl::StrCat(kLane, "/ran");
  std::string term_marker = absl::StrCat(kLane, "/term_seen");
  ASSERT_OK_AND_ASSIGN(Started started,
                       Start(host_, Argv({std::string(kProbe), "catch-term",
                                          ran_marker, term_marker})));
  testonly::ExpectSigtermOfThePayloadRunsItsHandler(
      std::move(started), Outside(ran_marker), Outside(term_marker));
}

}  // namespace
}  // namespace dcfs
