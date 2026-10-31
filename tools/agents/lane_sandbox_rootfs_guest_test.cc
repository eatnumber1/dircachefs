// SPDX-License-Identifier: MIT
// lane_sandbox_launcher --rootfs and --json_status_fd end to end with the
// pinned bubblewrap, in a QEMU guest, as an ordinary user
// (docs/plan/notes/lane-rootfs-wiring-2026-10-28.md, sections 1 to 3 and 6;
// docs/plan/notes/lane-sandbox-2026-10-27.md).
//
// The rootfs is a tiny synthetic tree: a tar made by TarBuilder holding busybox
// (the guest's own, a static program) as the shell, the probe, and the
// directory skeleton and a small etc/ of the lane set, unpacked by the
// production path (lane_rootfs::Ensure, with the .sha256 file the test writes
// as the build does) by a process that is an ordinary user. Its programs are
// static, so what these tests settle is where each file the sandbox shows
// comes from, not the dynamic loader. The lane set's own glibc programs are
// not run here.
//
// The launcher is run as the same ordinary user: after the test has entered
// the host root as testonly/lane_sandbox_guest.h does, the probe's `runas`
// subcommand (testonly/lane_sandbox_probe.cc) drops to the ids (setgroups,
// setresgid, setresuid) and execs it.

#include <signal.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/debian/lane_rootfs_extract.h"
#include "third_party/debian/sha256.h"
#include "third_party/debian/testonly/tar_builder.h"
#include "tools/agents/testonly/lane_sandbox_guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::dcfs::tar_tree::TarBuilder;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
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

// The files `data` put in the guest (test/qemu/qemu_cc_test.bzl).
constexpr std::string_view kBwrapData = "/test/data/root/usr/bin/bwrap.static";
constexpr std::string_view kLauncherData =
    "/test/data/lane_sandbox_launcher_static";
constexpr std::string_view kProbeData = "/test/data/lane_sandbox_probe";

// Where things are in the host root, which is also where the launcher sees
// them. None is below /usr: the host's /usr holds only a marker.
constexpr std::string_view kBwrap = "/opt/lane/bwrap";
constexpr std::string_view kLauncher = "/opt/lane/lane_sandbox_launcher";
constexpr std::string_view kDropper = "/opt/lane/probe";
constexpr std::string_view kHome = "/home";
constexpr std::string_view kCache = "/home/.cache/bazel";
// The host's gate slots, which the launcher refuses to start a lane without
// (the image mode too): below the host's /tmp, which the lane has private.
constexpr std::string_view kSlots = "/tmp/slots";
// The directory the extractor's trees are in is below HOME, as
// ~/.cache/dcfs/lane-rootfs is.
constexpr std::string_view kRootfsCache = "/home/.cache/dcfs/lane-rootfs";
constexpr std::string_view kLane = "/main/lanes/lane-1";
// A lane below /var, which the rootfs has as a directory: bubblewrap cannot
// make /var/lanes below the read-only bind of it.
constexpr std::string_view kLaneBelowImage = "/var/lanes/lane-1";
constexpr std::string_view kCgroup = "/sys/fs/cgroup";
constexpr std::string_view kHostMarker = "/usr/lane_host_marker";
constexpr std::string_view kImageMarker = "/usr/share/lane_synthetic_marker";
constexpr std::string_view kRootOwned = "/main/lanes/lane-1/root_owned";

// The ordinary user, as the ids of the guest: not root, and neither the
// overflow ids (65534, user_namespaces(7)) nor any id the guest uses.
constexpr uid_t kUser = 4711;
constexpr gid_t kGroup = 4712;
constexpr unsigned kOverflowId = 65534;
// The descriptor number the launcher is given as the status stream.
constexpr int kStatusFd = 9;
// EROFS (errno-base.h: 30).
constexpr int kReadOnlyFilesystem = 30;

constexpr mode_t kDataMode = 0644;
constexpr mode_t kDirectoryMode = 0755;

// The tar of the synthetic rootfs: the lane set's shape (not usr-merged, /lib64
// a link, the names the launcher mounts onto present, an etc/ with a file of
// its own, files the host also supplies, a link the host also supplies, and
// links and directories) around busybox and the probe.
std::string MakeTar(std::string_view busybox, std::string_view probe) {
  TarBuilder tar;
  tar.Mode(0755);
  for (std::string_view dir :
       {"usr", "usr/bin", "usr/share", "bin", "sbin", "lib", "var", "etc",
        "etc/ssl", "proc", "sys", "dev", "tmp", "home", "run"}) {
    tar.Dir(dir);
  }
  tar.File("usr/bin/probe", probe).File("bin/busybox", busybox);
  for (std::string_view applet : {"sh", "true", "false", "cat"}) {
    tar.Symlink(absl::StrCat("bin/", applet), "busybox");
  }
  tar.Symlink("lib64", "lib");
  tar.Mode(kDataMode);
  tar.File("usr/share/lane_synthetic_marker", "synthetic");
  tar.File("etc/os-release", "image-os");
  tar.File("etc/resolv.conf", "image-resolv");
  tar.File("etc/passwd", "image-passwd");
  tar.File("etc/ssl/ca.crt", "image-ca");
  tar.Symlink("etc/alternatives", "/usr/lib/alternatives");
  // The host supplies /etc/localtime as a file; the image's link is dangling
  // here, as the lane set's is until a tzdata file is put there.
  tar.Symlink("etc/localtime", "../usr/share/zoneinfo/UTC");
  return tar.Finish();
}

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

class LaneSandboxRootfsGuestTest : public ::testing::Test {
 protected:
  // The host root and the rootfs are made once: every run enters the host
  // root in a mount namespace of its own, and each test writes to files of its
  // own.
  static void SetUpTestSuite() { suite_status_ = MakeSuite(); }
  static void TearDownTestSuite() { testonly::RemoveAll(host_); }

  void SetUp() override { ASSERT_THAT(suite_status_, IsOk()); }

  static std::string Outside(std::string_view inside) {
    return absl::StrCat(host_, inside);
  }

  static absl::Status MakeSuite() {
    ASSIGN_OR_RETURN(host_, syscalls::mkdtemp("/tmp/lane_host.XXXXXX"));
    // mkdtemp makes it 0700, and the ordinary user has to get through it.
    RETURN_IF_ERROR(syscalls::chmod(host_, kDirectoryMode));
    // The launcher is to find its runfiles where the test puts them.
    if (unsetenv("RUNFILES_DIR") != 0 ||
        unsetenv("RUNFILES_MANIFEST_FILE") != 0) {
      return absl::InternalError("unsetenv failed");
    }
    for (std::string_view dir : std::initializer_list<std::string_view>{
             "/usr", "/etc", "/etc/ssl", "/proc", "/dev", "/tmp", "/cov",
             "/opt/lane", kCache, kRootfsCache, kLane, kLaneBelowImage, kCgroup,
             kSlots}) {
      RETURN_IF_ERROR(MakeDirectories(Outside(dir)));
    }
    // The ordinary user's: the lanes, to write to, and the directories the
    // extractor makes the tree in.
    for (std::string_view dir : std::initializer_list<std::string_view>{
             "/main/lanes/lane-1", "/var/lanes/lane-1", "/home/.cache/dcfs",
             kRootfsCache}) {
      RETURN_IF_ERROR(
          syscalls::fchownat(DirFd::Cwd(), Outside(dir), kUser, kGroup, 0));
    }
    RETURN_IF_ERROR(CopyExecutable(kBwrapData, Outside(kBwrap)));
    RETURN_IF_ERROR(CopyExecutable(kLauncherData, Outside(kLauncher)));
    RETURN_IF_ERROR(CopyExecutable(kProbeData, Outside(kDropper)));

    // The host: a marker in its /usr, the files /etc shows from it, and files
    // of it that must stay out of the sandbox.
    RETURN_IF_ERROR(WriteFile(Outside(kHostMarker), "host", kDataMode));
    for (const auto &[name, text] :
         std::vector<std::pair<std::string, std::string>>{
             {"resolv.conf", "host-resolv"},
             {"hosts", "host-hosts"},
             {"nsswitch.conf", "host-nsswitch"},
             {"localtime", "host-localtime"},
             {"passwd", absl::StrCat("lane:x:", kUser, ":", kGroup, "::/:/\n")},
             {"group", absl::StrCat("lane:x:", kGroup, ":\n")},
             {"host_only", "host-only"},
             {"ld.so.cache", "host-ldcache"},
             {"ssl/host.crt", "host-ca"}}) {
      RETURN_IF_ERROR(
          WriteFile(Outside(absl::StrCat("/etc/", name)), text, kDataMode));
    }
    // A file the user namespace does not map the owner of (root's).
    RETURN_IF_ERROR(WriteFile(Outside(kRootOwned), "root", kDataMode));
    // The host's gate slot, and a file of the host's own /tmp.
    RETURN_IF_ERROR(WriteFile(Outside(absl::StrCat(kSlots, "/from_host")),
                              "slot", kDataMode));
    RETURN_IF_ERROR(WriteFile(Outside("/tmp/host_only"), "host", kDataMode));

    // The rootfs, unpacked as the ordinary user by the production code.
    ASSIGN_OR_RETURN(std::string busybox,
                     testonly::ReadFileToString(testonly::kGuestBusybox));
    ASSIGN_OR_RETURN(std::string probe, testonly::ReadFileToString(kProbeData));
    const std::string tar = MakeTar(busybox, probe);
    const std::string tar_path = Outside("/opt/lane/rootfs.tar");
    const std::string sha_path = Outside("/opt/lane/rootfs.tar.sha256");
    RETURN_IF_ERROR(WriteFile(tar_path, tar, kDataMode));
    RETURN_IF_ERROR(WriteFile(
        sha_path, absl::StrCat(sha256::Hex(tar), "  rootfs.tar\n"), kDataMode));
    RETURN_IF_ERROR(ExtractAsUser({.tar_path = tar_path,
                                   .sha256_path = sha_path,
                                   .cache_root = Outside(kRootfsCache)}));
    rootfs_ = absl::StrCat(kRootfsCache, "/", sha256::Hex(tar), "-v",
                           lane_rootfs::kFormatVersion);
    return syscalls::stat(Outside(rootfs_)).status();
  }

  // lane_rootfs::Ensure in a child that is the ordinary user, so that the tree
  // is the user's, as when foreman launch extracts it.
  static absl::Status ExtractAsUser(const lane_rootfs::Options &options) {
    ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
    if (pid == 0) {
      absl::Status status = syscalls::setgroups({});
      if (status.ok()) status = syscalls::setresgid(kGroup, kGroup, kGroup);
      if (status.ok()) status = syscalls::setresuid(kUser, kUser, kUser);
      if (status.ok()) status = lane_rootfs::Ensure(options).status();
      if (!status.ok()) {
        absl::FPrintF(stderr, "extract as the user: %s\n", status.ToString());
      }
      syscalls::_exit(status.ok() ? 0 : 1);
    }
    int wait_status = 0;
    RETURN_IF_ERROR(syscalls::waitpid(pid, &wait_status, 0).status());
    if (!WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0) {
      return absl::InternalError(
          absl::StrCat("the extractor failed, wait status ", wait_status));
    }
    return absl::OkStatus();
  }

  // The launcher's argv for the fixtures, then `extra` (which may repeat a
  // flag: the last wins), then `command`.
  static std::vector<std::string> Argv(
      const std::vector<std::string> &command,
      const std::vector<std::string> &extra = {}) {
    std::vector<std::string> argv = {std::string(kLauncher),
                                     absl::StrCat("--bwrap=", kBwrap),
                                     absl::StrCat("--rootfs=", rootfs_),
                                     absl::StrCat("--lane=", kLane),
                                     absl::StrCat("--home=", kHome),
                                     absl::StrCat("--bazel_cache=", kCache),
                                     absl::StrCat("--gate_slots=", kSlots)};
    argv.insert(argv.end(), extra.begin(), extra.end());
    argv.emplace_back("--");
    argv.insert(argv.end(), command.begin(), command.end());
    return argv;
  }

  // The run: as the ordinary user, with the guest's cgroup v2 files bound into
  // the host root and, if `status`, the stream on kStatusFd.
  static StartOptions Options(bool status = false) {
    StartOptions options;
    options.run_as = testonly::RunAs{
        .uid = kUser, .gid = kGroup, .program = std::string(kDropper)};
    options.setup = [] {
      return backing::Mount(std::string(kCgroup).c_str(), Outside(kCgroup),
                            nullptr, MS_BIND | MS_REC, nullptr);
    };
    if (status) options.status_fd = kStatusFd;
    return options;
  }

  static absl::StatusOr<Outcome> Run(const std::vector<std::string> &command,
                                     const std::vector<std::string> &extra = {},
                                     bool status = false) {
    ASSIGN_OR_RETURN(Started started,
                     Start(host_, Argv(command, extra), Options(status)));
    return Finish(std::move(started));
  }

  // The probe's answers of one subcommand, one entry per output line.
  static absl::StatusOr<std::vector<std::string>> Probe(
      const std::vector<std::string> &args) {
    std::vector<std::string> command = {"/usr/bin/probe"};
    command.insert(command.end(), args.begin(), args.end());
    ASSIGN_OR_RETURN(Outcome outcome, Run(command));
    if (outcome.exit_status != 0) {
      return absl::InternalError(
          absl::StrCat("exit ", outcome.exit_status, ": ", outcome.output));
    }
    return std::vector<std::string>(
        absl::StrSplit(outcome.output, '\n', absl::SkipEmpty()));
  }

  // The launcher run as the ordinary user, with `directory` (in the host root)
  // at `mode`: root bypasses the permission bits, so only here, after the drop
  // to the user, can opendir(3) of a directory fail with EACCES. The mode is
  // put back for the tests that follow.
  static void ExpectLauncherRefusesDirectoryWithMode(
      const std::string &directory, mode_t mode) {
    const std::string path = Outside(directory);
    absl::StatusOr<struct stat> before = syscalls::stat(path);
    ASSERT_THAT(before, IsOk());
    absl::Cleanup restore = [&] {
      syscalls::chmod(path, before->st_mode & 07777).IgnoreError();
    };
    ASSERT_THAT(syscalls::chmod(path, mode), IsOk());
    ASSERT_OK_AND_ASSIGN(Outcome outcome, Run({"/bin/true"}));
    EXPECT_EQ(outcome.exit_status, 125) << outcome.output;
    EXPECT_THAT(outcome.output, HasSubstr(directory)) << outcome.output;
    EXPECT_THAT(outcome.output, HasSubstr("ermission denied"))
        << outcome.output;
  }

  static inline std::string host_;
  static inline std::string rootfs_;  // in the host root
  static inline absl::Status suite_status_;
};

TEST_F(LaneSandboxRootfsGuestTest, TheProgramsAndFilesComeFromTheRootfs) {
  // The probe is the image's: the kernel's answer for its own executable.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> exe,
                       Probe({"readlink", "/proc/self/exe"}));
  EXPECT_THAT(exe, ElementsAre("/usr/bin/probe"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> marker,
                       Probe({"read", std::string(kImageMarker)}));
  EXPECT_THAT(marker, ElementsAre("synthetic"));
  // The shell is the image's busybox, through the link the image has for it.
  ASSERT_OK_AND_ASSIGN(
      Outcome shell,
      Run({"/bin/sh", "-c", "cat /usr/share/lane_synthetic_marker"}));
  EXPECT_EQ(shell.exit_status, 0) << shell.output;
  EXPECT_EQ(shell.output, "synthetic");
}

TEST_F(LaneSandboxRootfsGuestTest, TheHostsUsrAndItsOwnFilesAreNotVisible) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> exists,
                       Probe({"exists", std::string(kHostMarker),
                              "/opt/lane/bwrap", "/opt", "/cov", "/test"}));
  EXPECT_THAT(exists, ElementsAre(absl::StrCat(kHostMarker, " no"),
                                  "/opt/lane/bwrap no", "/opt no", "/cov no",
                                  "/test no"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> usr, Probe({"list", "/usr"}));
  EXPECT_THAT(usr, UnorderedElementsAre("bin", "share"));
  // The root: the image's directories and links, what the launcher mounts, and
  // the parent of the lane.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> root, Probe({"list", "/"}));
  EXPECT_THAT(root, UnorderedElementsAre("bin", "dev", "etc", "home", "lib",
                                         "lib64", "main", "proc", "sbin", "sys",
                                         "tmp", "usr", "var"));
  // The image's bind is read-only: the user cannot add to /usr.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> written,
                       Probe({"write", "/usr/made_inside"}));
  EXPECT_THAT(written,
              ElementsAre(absl::StrCat("write ", kReadOnlyFilesystem)));
}

TEST_F(LaneSandboxRootfsGuestTest, EtcIsTheImagesWithTheHostsFilesOverIt) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, Probe({"list", "/etc"}));
  // Neither host_only, ld.so.cache nor the host's ssl are shown; the image's
  // alternatives and ssl are.
  EXPECT_THAT(names,
              UnorderedElementsAre("os-release", "resolv.conf", "hosts",
                                   "nsswitch.conf", "localtime", "passwd",
                                   "group", "alternatives", "ssl"));
  for (const auto &[file, text] :
       std::vector<std::pair<std::string, std::string>>{
           {"os-release", "image-os"},      // the image's, the host lacks it
           {"resolv.conf", "host-resolv"},  // the host's over the image's
           {"passwd", absl::StrCat("lane:x:", kUser, ":", kGroup, "::/:/")},
           {"hosts", "host-hosts"},
           {"localtime", "host-localtime"},  // over the image's link
           {"ssl/ca.crt", "image-ca"}}) {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> contents,
                         Probe({"read", absl::StrCat("/etc/", file)}));
    EXPECT_THAT(contents, ElementsAre(text)) << file;
  }
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> link,
                       Probe({"readlink", "/etc/alternatives"}));
  EXPECT_THAT(link, ElementsAre("/usr/lib/alternatives"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> absent,
                       Probe({"exists", "/etc/host_only", "/etc/ld.so.cache",
                              "/etc/ssl/host.crt"}));
  EXPECT_THAT(absent, ElementsAre("/etc/host_only no", "/etc/ld.so.cache no",
                                  "/etc/ssl/host.crt no"));
  // /etc is a tmpfs: a file the image lacks can be added.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> added,
                       Probe({"write", "/etc/made_inside"}));
  EXPECT_THAT(added, ElementsAre("write ok"));
}

TEST_F(LaneSandboxRootfsGuestTest, ProcAndTheCgroupFilesAreVisibleReadOnly) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> exists,
                       Probe({"exists", "/proc/self/status",
                              absl::StrCat(kCgroup, "/cgroup.controllers")}));
  EXPECT_THAT(exists,
              ElementsAre("/proc/self/status yes",
                          absl::StrCat(kCgroup, "/cgroup.controllers yes")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> written,
                       Probe({"write", absl::StrCat(kCgroup, "/made_inside")}));
  EXPECT_THAT(written,
              ElementsAre(absl::StrCat("write ", kReadOnlyFilesystem)));
}

// The slots apply to this mode too: /tmp is the lane's own, and the host's
// slots directory is bound into it after.
TEST_F(LaneSandboxRootfsGuestTest, TheGateSlotsAreTheHostsAndTmpIsNot) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> slots,
                       Probe({"read", absl::StrCat(kSlots, "/from_host")}));
  EXPECT_THAT(slots, ElementsAre("slot"));
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> exists,
      Probe({"exists", "/tmp/host_only", absl::StrCat(kSlots, "/from_host")}));
  EXPECT_THAT(exists, ElementsAre("/tmp/host_only no",
                                  absl::StrCat(kSlots, "/from_host yes")));
}

TEST_F(LaneSandboxRootfsGuestTest,
       TheUserIsTheOrdinaryUsersAndOwnersAreMapped) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> status,
                       Probe({"read", "/proc/self/status"}));
  // Uid: real, effective, saved, filesystem (proc_pid_status(5)).
  EXPECT_THAT(status,
              Contains(AllOf(HasSubstr("Uid:"),
                             HasSubstr(absl::StrCat(kUser, "\t", kUser, "\t",
                                                    kUser, "\t", kUser)))));
  EXPECT_THAT(status, Contains(HasSubstr(absl::StrCat("Gid:\t", kGroup))));
  const std::string mapped = absl::StrCat(kUser, " ", kGroup);
  // What the extractor wrote, as the user: the user's, mapped to itself. The
  // lane is the user's too; a file of root's is not mapped, and shows the
  // overflow ids (user_namespaces(7), "Unmapped user and group IDs").
  for (const auto &[path, owner] :
       std::vector<std::pair<std::string, std::string>>{
           {"/usr/bin/probe", mapped},
           {"/etc/os-release", mapped},
           {std::string(kLane), mapped},
           {std::string(kRootOwned),
            absl::StrCat(kOverflowId, " ", kOverflowId)}}) {
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> answer,
                         Probe({"owner", path}));
    EXPECT_THAT(answer, ElementsAre(owner)) << path;
  }
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> map,
                       Probe({"read", "/proc/self/uid_map"}));
  // "ID-inside ID-outside length" (user_namespaces(7)): one id, the user's.
  // Read from inside, the second field is relative to the parent namespace
  // (the same-namespace case of the man page). It is 0, not the user's id:
  // the lane set mounts /dev, which makes bubblewrap 0.12.0 map the user to 0
  // first (to mount devpts) and then unshare a second user namespace in which
  // the user is its own id again (bubblewrap.c: opt_needs_devpts, then
  // write_uid_gid_map (opt_sandbox_uid, ns_uid, ...) with ns_uid 0). The
  // parent is therefore that first namespace. What the user's id is outside is
  // asserted by TheNamespaceIsMadeByTheOrdinaryUser.
  std::vector<std::string_view> fields =
      absl::StrSplit(map.front(), absl::ByAnyChar(" \t"), absl::SkipEmpty());
  ASSERT_EQ(fields.size(), 3u) << map.front();
  EXPECT_EQ(fields[0], absl::StrCat(kUser));
  EXPECT_EQ(fields[1], "0");
  EXPECT_EQ(fields[2], "1");
}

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

// The launcher starts as an ordinary user: the state the probe's `runas`
// leaves at its exec (setgroups, setresgid, setresuid, in that order,
// testonly/lane_sandbox_probe.cc), which the launcher passes to bubblewrap
// unchanged (it makes no id or capability call, lane_sandbox.cc).
TEST_F(LaneSandboxRootfsGuestTest, TheLauncherStartsAsAnOrdinaryUser) {
  ASSERT_OK_AND_ASSIGN(
      Started started,
      Start(host_, {std::string(kDropper), "read", "/proc/self/status"},
            Options()));
  ASSERT_OK_AND_ASSIGN(Outcome outcome, Finish(std::move(started)));
  ASSERT_EQ(outcome.exit_status, 0) << outcome.output;
  ExpectOrdinaryCredentials(outcome.output);
  // bubblewrap sets the bit itself (bubblewrap.c:2888, prctl
  // (PR_SET_NO_NEW_PRIVS)), so the launcher does not.
  EXPECT_EQ(StatusField(outcome.output, "NoNewPrivs"), "0");
}

// The namespace is made by an ordinary user: seen from the guest's root, in
// the initial user namespace, the processes of the sandbox are the user's and
// hold no capability, and the user's id inside maps to the user's id outside
// (field two of uid_map is relative to the reader when it is in another
// namespace, user_namespaces(7)). Together with
// TheUserIsTheOrdinaryUsersAndOwnersAreMapped, whose reading from inside is
// "4711 0 1", this is the whole chain: host 4711 is 0 in bubblewrap's first
// namespace and 4711 in its second.
TEST_F(LaneSandboxRootfsGuestTest, TheNamespaceIsMadeByTheOrdinaryUser) {
  ASSERT_OK_AND_ASSIGN(
      Started started,
      Start(host_, Argv({"/usr/bin/probe", "daemon"}), Options()));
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

// --- A rootfs the user cannot read ----------------------------------------

// The rootfs can be searched (its usr resolves) but not listed: the names of
// its root cannot be read.
TEST_F(LaneSandboxRootfsGuestTest, ARootfsThatCannotBeListedIsRefused) {
  ExpectLauncherRefusesDirectoryWithMode(rootfs_, 0111);
}

// Its etc can be searched (it is a directory) but not listed.
TEST_F(LaneSandboxRootfsGuestTest, AnEtcThatCannotBeListedIsRefused) {
  ExpectLauncherRefusesDirectoryWithMode(absl::StrCat(rootfs_, "/etc"), 0111);
}

// --- The status stream (bwrap.xml of bubblewrap 0.12.0, --json-status-fd) ---

TEST_F(LaneSandboxRootfsGuestTest, ThePayloadsExitCodeFollowsItsChildPid) {
  for (int code : {0, 1}) {
    SCOPED_TRACE(code);
    ASSERT_OK_AND_ASSIGN(
        Outcome outcome,
        Run({code == 0 ? "/bin/true" : "/bin/false"}, {"--json_status_fd=9"},
            /*status=*/true));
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
TEST_F(LaneSandboxRootfsGuestTest, ASetupBubblewrapCannotDoHasNoExitCode) {
  // The rootfs has /var, bound read-only, so /var/lanes cannot be made in it.
  ASSERT_OK_AND_ASSIGN(
      Outcome outcome,
      Run({"/bin/true"},
          {absl::StrCat("--lane=", kLaneBelowImage), "--json_status_fd=9"},
          /*status=*/true));
  EXPECT_EQ(outcome.exit_status, 1) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr("bwrap:"));
  EXPECT_THAT(outcome.status, HasSubstr("\"child-pid\"")) << outcome.status;
  EXPECT_THAT(outcome.status, Not(HasSubstr("exit-code"))) << outcome.status;
  EXPECT_EQ(ExitCodeIn(outcome.status), std::nullopt);
}

// The launcher refuses a lane that does not exist before bubblewrap starts:
// 125, and nothing is written to the stream.
TEST_F(LaneSandboxRootfsGuestTest, ALaneThatDoesNotExistIsRefusedWithNoStatus) {
  ASSERT_OK_AND_ASSIGN(
      Outcome outcome,
      Run({"/bin/true"}, {"--lane=/main/lanes/missing", "--json_status_fd=9"},
          /*status=*/true));
  EXPECT_EQ(outcome.exit_status, 125) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr("does not exist"));
  EXPECT_EQ(outcome.status, "");
}

// --- Killing the launcher ends everything inside --------------------------

TEST_F(LaneSandboxRootfsGuestTest, SigkillOfTheLauncherEndsEveryProcessInside) {
  ASSERT_OK_AND_ASSIGN(
      Started started,
      Start(host_, Argv({"/usr/bin/probe", "daemon"}), Options()));
  testonly::ExpectSigkillOfTheLauncherEndsEveryProcessInside(
      std::move(started));
}

}  // namespace
}  // namespace dcfs
