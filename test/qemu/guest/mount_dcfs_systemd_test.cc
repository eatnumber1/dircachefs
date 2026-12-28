// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs as a machine runs it: through util-linux's mount(8), umount(8) and
// fsck(8), fstab and systemd's mount units, in a Debian cloud image
// (test/qemu/README.md, "The systemd guest"). The first boot runs every suite
// but SecondBootTest and leaves the mounts of fstab up; the second checks what
// the reboot made of them.
//
// The program is also the helper that says it ran: a link to it named
// umount.fuse or umount.fuse.dcfs in /sbin writes its arguments down and
// becomes the real one.
#include <fcntl.h>
// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers)
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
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
#include "bedrock/proc_file.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/disk_requests.h"
#include "test/qemu/guest/mount_programs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::_;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ContainsRegex;
using ::testing::Each;
using ::testing::Field;
using ::testing::Ge;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::ResultOf;
using ::testing::SizeIs;

// The disks by their LUN: the kernel's own names follow its probes, and a
// reboot can swap them (guest/init).
constexpr std::string_view kDisk = "/dev/dcfs-scsi/sda";
constexpr std::string_view kXfsDisk = "/dev/dcfs-scsi/sdb";
constexpr std::string_view kBtrfsDisk = "/dev/dcfs-scsi/sdc";
constexpr std::string_view kNoDisk = "0e0e0e0e-dead-4bee-8f00-000000000001";

constexpr std::string_view kCaches = "/var/cache/dcfs";
constexpr std::string_view kFstab = "/etc/fstab";
constexpr std::string_view kSource = "/srv/live";
// It has no mount below it, as /srv/raw does: dcfs refuses such a source.
constexpr std::string_view kNestedSource = "/srv/nested";
constexpr std::string_view kMnt = "/mnt/m";
constexpr std::string_view kFirstBootDone = "/var/lib/dcfs-test/boot1";

constexpr std::string_view kUmountFuse = "/sbin/umount.fuse";
constexpr std::string_view kUmountFuseDcfs = "/sbin/umount.fuse.dcfs";
constexpr std::string_view kHelperLog = "/tmp/helper.log";

// The exit statuses of mount(8) and fsck(8), "EXIT STATUS".
constexpr int kMountUsage = 1;
constexpr int kMountFailed = 32;
constexpr int kFsckCorrected = 1;
constexpr int kFsckUncorrected = 4;

// That a call fails with `error`, an errno.
auto FailsWith(int error) {
  return ResultOf(
      "errno", [](const absl::Status &status) { return CarriedErrno(status); },
      error);
}

absl::StatusOr<Outcome> RunTool(std::string_view program,
                                const std::vector<std::string> &args,
                                const ProgramSetting &setting = {}) {
  std::vector<std::string> argv = {std::string(program)};
  argv.insert(argv.end(), args.begin(), args.end());
  return RunAs(program, argv, setting);
}

absl::StatusOr<Outcome> MountWith(const std::vector<std::string> &args) {
  return RunTool("/usr/bin/mount", args);
}

absl::StatusOr<Outcome> Umount(const std::vector<std::string> &args) {
  return RunTool("/usr/bin/umount", args);
}

absl::StatusOr<Outcome> Fsck(const std::vector<std::string> &args) {
  return RunTool("/usr/sbin/fsck", args);
}

absl::StatusOr<Outcome> Systemctl(const std::vector<std::string> &args) {
  return RunTool("/usr/bin/systemctl", args);
}

// What `program` says, without the end of its line, if it ends well.
absl::StatusOr<std::string> LineOf(std::string_view program,
                                   const std::vector<std::string> &args) {
  ASSIGN_OR_RETURN(Outcome outcome, RunTool(program, args));
  if (outcome.status != 0) {
    return FailedPreconditionErrorBuilder()
           << program << " " << absl::StrJoin(args, " ") << ": exit "
           << outcome.status << ": " << outcome.said;
  }
  return std::string(absl::StripSuffix(outcome.said, "\n"));
}

// "active", "inactive", "failed" and so on.
absl::StatusOr<std::string> StateOf(const std::string &unit) {
  ASSIGN_OR_RETURN(Outcome outcome, Systemctl({"is-active", unit}));
  return std::string(absl::StripSuffix(outcome.said, "\n"));
}

absl::StatusOr<std::string> PropertyOf(const std::string &unit,
                                       const std::string &property) {
  return LineOf("/usr/bin/systemctl",
                {"show", "-p", property, "--value", unit});
}

// A property that is a time of the monotonic clock; 0 is never.
absl::StatusOr<uint64_t> TimeOf(const std::string &unit,
                                const std::string &property) {
  ASSIGN_OR_RETURN(std::string text, PropertyOf(unit, property));
  uint64_t time = 0;
  if (!absl::SimpleAtoi(text, &time)) {
    return DataLossErrorBuilder() << unit << " " << property << "=" << text;
  }
  return time;
}

// The messages of the journal that `args` choose. journald takes a datagram
// when it comes to it: `--sync` returns once it has written all it received.
absl::StatusOr<std::vector<std::string>> Journal(
    const std::vector<std::string> &args) {
  constexpr std::string_view kJournalctl = "/usr/bin/journalctl";
  RETURN_IF_ERROR(LineOf(kJournalctl, {"--sync"}).status());
  std::vector<std::string> all = {"--no-pager", "-o", "cat"};
  all.insert(all.end(), args.begin(), args.end());
  ASSIGN_OR_RETURN(std::string text, LineOf(kJournalctl, all));
  return std::vector<std::string>(
      absl::StrSplit(text, '\n', absl::SkipEmpty()));
}

// The lines of a program's output that are dcfs's errors.
std::vector<std::string> ErrorLines(const std::string &said) {
  std::vector<std::string> errors;
  for (std::string_view line : absl::StrSplit(said, '\n')) {
    if (line.size() > 1 && line[0] == 'E' &&
        absl::ascii_isdigit(static_cast<unsigned char>(line[1]))) {
      errors.emplace_back(line);
    }
  }
  return errors;
}

auto SaysOneError() {
  return ResultOf("the lines of errors", ErrorLines, SizeIs(1));
}

// The topmost mount at `mountpoint`.
absl::StatusOr<Mount> TopAt(std::string_view mountpoint) {
  ASSIGN_OR_RETURN(std::vector<Mount> mounts, MountsAt(mountpoint));
  if (mounts.empty()) {
    return NotFoundErrorBuilder() << "nothing is mounted at " << mountpoint;
  }
  return std::move(mounts.back());
}

auto IsDcfsOf(std::string_view source) {
  return IsOkAndHolds(AllOf(Field("type", &Mount::type, "fuse.dcfs"),
                            Field("source", &Mount::source, source)));
}

auto HasOption(std::string_view option) {
  return IsOkAndHolds(
      Field("options", &Mount::options, Contains(std::string(option))));
}

auto HoldsText(std::string_view text) {
  return IsOkAndHolds(absl::StrCat(text, "\n"));
}

// That a line has `text`, which is in lower case, in any case.
auto HoldsInAnyCase(std::string_view text) {
  return ResultOf(
      [](std::string_view line) { return absl::AsciiStrToLower(line); },
      HasSubstr(text));
}

absl::StatusOr<size_t> CountDcfsMounts() {
  ASSIGN_OR_RETURN(std::string table, ReadMountinfo());
  std::vector<std::string> lines = absl::StrSplit(table, '\n');
  return absl::c_count_if(lines, [](std::string_view line) {
    return absl::StrContains(line, " - fuse.dcfs ");
  });
}

std::string CacheOption(std::string_view name) {
  return absl::StrCat("cache_db=", kCaches, "/", name, ".db");
}

// `mount -t dcfs` of kSource at kMnt with the cache `name`.
absl::StatusOr<Outcome> MountDcfs(std::string_view name,
                                  std::string_view options = "") {
  return MountWith(
      {"-t", "dcfs", "-o",
       absl::StrCat(options, options.empty() ? "" : ",", CacheOption(name)),
       std::string(kSource), std::string(kMnt)});
}

absl::Status Link(std::string_view target, std::string_view path) {
  absl::Status gone = syscalls::unlink(path);
  if (!gone.ok() && !absl::IsNotFound(gone)) return gone;
  return syscalls::symlink(target, path);
}

// The helpers as the tests want them: umount.fuse.dcfs, which guest/init
// installs, and umount.fuse, which the administrator may add (docs/manual.md,
// "Installing"), so that a plain `umount PATH` waits for the daemon too.
absl::Status InstallHelpers() {
  RETURN_IF_ERROR(Link("/usr/local/bin/umount.fuse.dcfs", kUmountFuseDcfs));
  return Link("/usr/local/bin/umount.fuse", kUmountFuse);
}

// Makes the helper at `path` this program, and its log empty.
absl::Status RecordHelper(std::string_view path) {
  RETURN_IF_ERROR(WriteStringToFile(kHelperLog, ""));
  ASSIGN_OR_RETURN(std::string self, syscalls::readlink("/proc/self/exe"));
  return Link(self, path);
}

// What the helper that RecordHelper installs does.
absl::Status RecordAndBecomeHelper(std::string_view name,
                                   std::vector<std::string> argv) {
  argv.front() = std::string(name);
  absl::StatusOr<std::string> log = ReadFileToString(kHelperLog);
  // At a reboot /tmp may be gone before the last mount is.
  if (absl::IsNotFound(log.status())) log = "";
  RETURN_IF_ERROR(log.status());
  RETURN_IF_ERROR(WriteStringToFile(
      kHelperLog, absl::StrCat(*log, absl::StrJoin(argv, " "), "\n")));
  return syscalls::execv(absl::StrCat("/usr/local/bin/", name), argv);
}

absl::StatusOr<std::string> UuidOf(std::string_view disk) {
  return LineOf("/usr/sbin/blkid",
                {"-s", "UUID", "-o", "value", std::string(disk)});
}

// One line of each kind that the guest can host: a filesystem by its UUID and
// a dcfs line over it, with ext4, xfs and btrfs; a dcfs line nested under one;
// _netdev over a local directory, for the order; a nofail line of a device
// that is not there; and, with noauto, one that fails to start, a parent and
// child to restart, which nothing requires, and a native bind under dcfs.
// no_prefetch_block_bitmaps: TheCacheSurvived counts the reads of that disk,
// and the kernel would make some of its own a while after the mount.
absl::StatusOr<std::string> FstabText() {
  ASSIGN_OR_RETURN(std::string ext4, UuidOf(kDisk));
  ASSIGN_OR_RETURN(std::string xfs, UuidOf(kXfsDisk));
  ASSIGN_OR_RETURN(std::string btrfs, UuidOf(kBtrfsDisk));
  auto after = [](std::string_view path) {
    return absl::StrCat("x-systemd.requires-mounts-for=", path);
  };
  // Without it systemd can forget the order of _netdev as it unmounts, and the
  // reboot never ends (README.md, "The systemd guest").
  constexpr std::string_view kOrdered = "x-systemd.after=network-online.target";
  constexpr std::string_view kInfo = "stderrthreshold=0";
  return absl::StrCat(
      "UUID=", ext4,
      " /srv/raw/data ext4 noatime,no_prefetch_block_bitmaps 0 2\n",  //
      "/srv/raw/data /data dcfs ", after("/srv/raw/data"), ",",
      CacheOption("data"), ",", kInfo, " 0 2\n",  //
      kNestedSource, " /data/sub dcfs ro,", CacheOption("sub"), ",", kInfo,
      " 0 0\n",  //
      kSource, " /mnt/live dcfs _netdev,", kOrdered, ",", after(kCaches), ",",
      CacheOption("live"), ",", kInfo, " 0 0\n",         //
      "UUID=", xfs, " /srv/raw/xfs xfs defaults 0 0\n",  //
      "/srv/raw/xfs /mnt/xfs dcfs ", after("/srv/raw/xfs"), ",",
      CacheOption("xfs"), ",", kInfo, " 0 0\n",                //
      "UUID=", btrfs, " /srv/raw/btrfs btrfs defaults 0 0\n",  //
      "/srv/raw/btrfs /mnt/btrfs dcfs ", after("/srv/raw/btrfs"), ",",
      CacheOption("btrfs"), ",", kInfo, " 0 0\n",  //
      "UUID=", kNoDisk,
      " /srv/raw/missing ext4 nofail,x-systemd.device-timeout=10min 0 0\n",
      "/srv/raw/missing /mnt/missing dcfs nofail,", after("/srv/raw/missing"),
      ",", CacheOption("missing"), " 0 0\n",  //
      kSource, " /mnt/fail dcfs noauto,bogus,", CacheOption("fail"),
      " 0 0\n",  //
      "/srv/rp /rp dcfs noauto,nofail,", CacheOption("rp"), " 0 0\n",
      "/srv/rc /rp/c dcfs noauto,nofail,", CacheOption("rc"), " 0 0\n",
      "/srv/ovsrc /srv/ovraw none bind,noauto,nofail 0 0\n",
      "/srv/ovraw /srv/ov dcfs noauto,nofail,", after("/srv/ovraw"), ",",
      CacheOption("ov"), " 0 0\n");
}

// The sources and fstab of the first boot.
class FirstBoot : public ::testing::Environment {
 public:
  void SetUp() override {
    ASSERT_THAT(InstallHelpers(), IsOk());
    ASSERT_THAT(RunCommand({"/usr/bin/mkdir",
                            "-p",
                            std::string(kCaches),
                            std::string(kSource),
                            std::string(kNestedSource),
                            std::string(kMnt),
                            "/data",
                            "/mnt/live",
                            "/mnt/missing",
                            "/mnt/fail",
                            "/mnt/xfs",
                            "/mnt/btrfs",
                            "/srv/raw/data",
                            "/srv/raw/xfs",
                            "/srv/raw/btrfs",
                            "/srv/raw/missing",
                            "/srv/rp/c",
                            "/srv/rc",
                            "/rp",
                            "/srv/ovsrc",
                            "/srv/ovraw",
                            "/srv/ov",
                            "/srv/ovraw2",
                            "/var/lib/dcfs-test"}),
                IsOk());
    ASSERT_THAT(syscalls::chmod(kCaches, S_IRWXU), IsOk());
    // The kernel mounts the xfs and the btrfs: the image has no tools of
    // theirs.
    std::pair<std::string_view, std::string_view> disks[] = {
        {kDisk, "/srv/raw/data"},
        {kXfsDisk, "/srv/raw/xfs"},
        {kBtrfsDisk, "/srv/raw/btrfs"}};
    for (const auto &[disk, path] : disks) {
      ASSERT_THAT(MountWith({std::string(disk), std::string(path)}),
                  Exits(0, _));
    }
    ASSERT_THAT(MakeDirectory("/srv/raw/data/sub"), IsOk());
    ASSERT_THAT(MakeDirectory("/srv/raw/data/d1"), IsOk());
    ASSERT_THAT(MakeDirectory("/srv/raw/data/d1/d2"), IsOk());
    std::pair<std::string_view, std::string_view> files[] = {
        {"/srv/raw/data/file", "content\n"},
        {"/srv/raw/data/d1/d2/deep.txt", "deep\n"},
        {"/srv/raw/data/sub/covered.txt", "under the mount point\n"},
        {"/srv/raw/xfs/xfs.txt", "xfs content\n"},
        {"/srv/raw/btrfs/btrfs.txt", "btrfs content\n"},
        {"/srv/live/live.txt", "live\n"},
        {"/srv/nested/raw.txt", "raw\n"},
        {"/srv/rc/rc.txt", "rc\n"},
        {"/srv/ovsrc/ov.txt", "ov\n"}};
    for (const auto &[path, text] : files) {
      ASSERT_THAT(WriteStringToFile(path, text), IsOk());
    }
    ASSERT_OK_AND_ASSIGN(std::string fstab, FstabText());
    ASSERT_THAT(WriteStringToFile(kFstab, fstab), IsOk());
    ASSERT_THAT(Systemctl({"daemon-reload"}), Exits(0, _));
  }
};

// The guest itself, in both boots.
TEST(MachineTest, SystemdAndUtilLinuxRunIt) {
  EXPECT_THAT(syscalls::readlink("/proc/1/exe"),
              IsOkAndHolds(testing::EndsWith("/systemd")));
  // Else a job is lost now and then (README.md, "The systemd guest").
  EXPECT_THAT(ReadFileToString("/proc/1/environ"),
              IsOkAndHolds(
                  HasSubstr("SYSTEMD_DEFAULT_MOUNT_RATE_LIMIT_BURST=1000000")));
  EXPECT_THAT(MountWith({"--version"}), Exits(0, HasSubstr("util-linux")));
  for (std::string_view helper :
       {"/sbin/mount.dcfs", "/sbin/mount.fuse.dcfs"}) {
    ASSERT_OK_AND_ASSIGN(struct stat file, syscalls::stat(helper));
    EXPECT_NE(file.st_mode & S_IXUSR, 0U) << helper;
  }
}

// The released image logs root in on the serial console without a password.
TEST(MachineTest, NobodyCanLogIn) {
  EXPECT_THAT(Systemctl({"is-enabled", "serial-getty@ttyS0.service"}),
              Exits(_, "masked\n"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> processes,
                       ListDirectory("/proc"));
  std::vector<std::string> names;
  for (const std::string &process : processes) {
    pid_t pid = 0;
    if (!absl::SimpleAtoi(process, &pid)) continue;
    absl::StatusOr<std::string> name =
        ReadFileToString(absl::StrCat("/proc/", pid, "/comm"));
    if (name.ok()) names.push_back(*name);  // else it has ended
  }
  EXPECT_THAT(names, Contains("systemd\n"));
  EXPECT_THAT(names,
              Each(Not(testing::AnyOf("agetty\n", "login\n", "getty\n"))));
  EXPECT_THAT(ReadFileToString("/etc/shadow"),
              IsOkAndHolds(ContainsRegex("(^|\n)root:[!*]")));
}

// Nothing in the image changes the quiet kernel that guest/init sets. A noisy
// guest keeps the kernel's own settings.
TEST(MachineTest, TheKernelStaysQuiet) {
  ASSERT_OK_AND_ASSIGN(std::string words, ReadFileToString("/proc/cmdline"));
  std::vector<std::string_view> split =
      absl::StrSplit(words, absl::ByAnyChar(" \n"));
  if (absl::c_linear_search(split, "dcfs_noisy=1")) return;
  std::pair<std::string_view, std::string_view> settings[] = {
      {"dirty_writeback_centisecs", "0"},
      {"dirty_expire_centisecs", "8640000"},
      {"laptop_mode", "0"},
      {"vfs_cache_pressure", "100"}};
  for (const auto &[name, value] : settings) {
    EXPECT_THAT(ReadFileToString(absl::StrCat("/proc/sys/vm/", name)),
                HoldsText(value))
        << name;
  }
}

// Checks that nothing of dcfs is left.
void ExpectNothingLeft() {
  EXPECT_THAT(Daemons(), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(CountDcfsMounts(), IsOkAndHolds(0U));
}

// The mounts that a test which failed left.
void DetachDcfsMounts() {
  LogIfFailed(Umount({"-l", "-a", "-t", "fuse.dcfs"}), "detaching the mounts");
}

// Mounts by hand. None is left when a test ends.
class CommandLineTest : public ::testing::Test {
 protected:
  void TearDown() override {
    ExpectNothingLeft();
    if (HasFailure()) DetachDcfsMounts();
    EXPECT_THAT(InstallHelpers(), IsOk());
  }

  // Unmounts kMnt. The statfs is a request behind the RELEASE of every file
  // closed before it, which the kernel sends in the background: without it the
  // mount may be busy.
  static absl::StatusOr<Outcome> UmountMnt() {
    RETURN_IF_ERROR(syscalls::statfs(kMnt).status());
    return Umount({std::string(kMnt)});
  }

  static absl::StatusOr<std::string> ReadLive() {
    return ReadFileToString(absl::StrCat(kMnt, "/live.txt"));
  }
};

TEST_F(CommandLineTest, MountRunsTheHelper) {
  ASSERT_THAT(MountDcfs("m1"), Exits(0, _));
  EXPECT_THAT(TheDaemon(), IsOk());
  EXPECT_THAT(TopAt(kMnt), IsDcfsOf(kSource));
  EXPECT_THAT(ReadLive(), HoldsText("live"));
  // The daemon has exited when umount returns.
  EXPECT_THAT(UmountMnt(), Exits(0, _));
}

// They are the helper's business, and no mistake.
TEST_F(CommandLineTest, TheOptionsLibmountAddsAreTaken) {
  ASSERT_THAT(MountDcfs("m2", "rw,nofail,_netdev,defaults"), Exits(0, _));
  EXPECT_THAT(ReadLive(), HoldsText("live"));
  EXPECT_THAT(UmountMnt(), Exits(0, _));
}

TEST_F(CommandLineTest, ARemountChangesTheMountOfDcfsAlone) {
  std::string mnt = std::string(kMnt);
  std::string file = absl::StrCat(kMnt, "/remounted");
  ASSERT_THAT(MountDcfs("m3"), Exits(0, _));
  EXPECT_THAT(MountWith({"-o", "remount,ro", mnt}), Exits(0, _));
  EXPECT_THAT(TopAt(kMnt), HasOption("ro"));
  EXPECT_THAT(WriteStringToFile(file, ""), FailsWith(EROFS));
  EXPECT_THAT(WriteStringToFile(absl::StrCat(kSource, "/backing"), ""), IsOk());
  EXPECT_THAT(MountWith({"-o", "remount,rw", mnt}), Exits(0, _));
  EXPECT_THAT(WriteStringToFile(file, ""), IsOk());
  // An option of the backing's own is ignored, with a warning that mount shows.
  EXPECT_THAT(
      MountWith({"-o", "remount,ro,noatime", mnt}),
      Exits(0, AllOf(ContainsRegex("(^|\n)W[0-9]"), HasSubstr("noatime"))));
  EXPECT_THAT(TopAt(kMnt), HasOption("ro"));
  EXPECT_THAT(MountWith({"-o", "remount,rw", mnt}), Exits(0, _));
  EXPECT_THAT(UmountMnt(), Exits(0, _));
}

// The daemon runs no umount of its own (russ, 2026-12-11: "Yes, on a signal
// just leave a dead mount."). The administrator's ends the mount, and the
// place serves again as usual.
TEST_F(CommandLineTest, ASigtermLeavesADeadMountThatUmountEnds) {
  ASSERT_THAT(MountDcfs("term"), Exits(0, _));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  ASSERT_THAT(syscalls::kill(daemon.pid, SIGTERM), IsOk());
  ASSERT_THAT(AwaitExit(daemon), IsOk());
  EXPECT_THAT(MountsAt(kMnt), IsOkAndHolds(SizeIs(1)));
  EXPECT_THAT(ListDirectory(kMnt).status(), FailsWith(ENOTCONN));
  EXPECT_THAT(Umount({std::string(kMnt)}), Exits(0, _));
  ASSERT_THAT(MountDcfs("term"), Exits(0, _));
  EXPECT_THAT(TopAt(kMnt), IsDcfsOf(kSource));
  EXPECT_THAT(UmountMnt(), Exits(0, _));
}

TEST_F(CommandLineTest, AKilledDaemonsMountIsDetachedAndMadeAgain) {
  ASSERT_THAT(MountDcfs("kill"), Exits(0, _));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  ASSERT_THAT(syscalls::kill(daemon.pid, SIGKILL), IsOk());
  ASSERT_THAT(AwaitExit(daemon), IsOk());
  EXPECT_THAT(ListDirectory(kMnt).status(), FailsWith(ENOTCONN));
  EXPECT_THAT(Umount({"-l", std::string(kMnt)}), Exits(0, _));
  ASSERT_THAT(MountDcfs("kill"), Exits(0, _));
  EXPECT_THAT(MountsAt(kMnt), IsOkAndHolds(SizeIs(1)));
  EXPECT_THAT(ReadLive(), HoldsText("live"));
  EXPECT_THAT(UmountMnt(), Exits(0, _));
}

// The new daemon finds the cache free: umount waited for the old one.
TEST_F(CommandLineTest, UmountThenMountAtOnce) {
  ASSERT_THAT(MountDcfs("again"), Exits(0, _));
  EXPECT_THAT(UmountMnt(), Exits(0, _));
  ASSERT_THAT(MountDcfs("again"), Exits(0, _));
  EXPECT_THAT(ReadLive(), HoldsText("live"));
  EXPECT_THAT(UmountMnt(), Exits(0, _));
}

// mount(8) ends with the helper's status and shows its one line.
TEST_F(CommandLineTest, AMistakeIsTheHelpersStatusAndMessage) {
  EXPECT_THAT(MountDcfs("bogus", "bogus"),
              Exits(kMountUsage, AllOf(SaysOneError(), HasSubstr("bogus"))));
  ExpectNothingLeft();
  EXPECT_THAT(MountDcfs("native", "noatime"),
              Exits(kMountUsage, HasSubstr("Unknown option noatime ")));
}

// A start that fails after the fork: another process writes the cache.
TEST_F(CommandLineTest, AFailedStartIsAFailedMount) {
  sqlite3::ConnectionFactory factory = {
      .path = absl::StrCat(kCaches, "/locked.db"), .vfs_name = ""};
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection writer, factory.Open());
  ASSERT_THAT(writer.Exec("BEGIN IMMEDIATE"), IsOk());
  EXPECT_THAT(MountDcfs("locked"),
              Exits(kMountFailed, AllOf(SaysOneError(), HasSubstr("locked"))));
  ASSERT_OK_AND_ASSIGN(std::vector<Daemon> ending, Daemons());
  for (const Daemon &daemon : ending) {
    EXPECT_THAT(AwaitExit(daemon), IsOk());
  }
  EXPECT_THAT(writer.Exec("ROLLBACK"), IsOk());
}

// libmount runs umount.<type>. A plain `umount PATH` has the type of statfs(2),
// which has no subtype.
TEST_F(CommandLineTest, APlainUmountLooksForUmountFuseAlone) {
  ASSERT_THAT(RecordHelper(kUmountFuseDcfs), IsOk());
  ASSERT_THAT(syscalls::unlink(kUmountFuse), IsOk());
  ASSERT_THAT(MountDcfs("h0"), Exits(0, _));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  std::pair<std::string, std::string> debug[] = {{"LIBMOUNT_DEBUG", "all"}};
  EXPECT_THAT(
      RunTool("/usr/bin/umount", {std::string(kMnt)}, {.environment = debug}),
      Exits(0, ContainsRegex("/sbin/umount\\.fuse +\\.\\.\\. not "
                             "found")));
  EXPECT_THAT(ReadFileToString(kHelperLog), IsOkAndHolds(""));
  EXPECT_THAT(AwaitExit(daemon), IsOk());
}

// `umount -c`, which systemd runs, has the type of the mount table.
TEST_F(CommandLineTest, UmountCRunsUmountFuseDcfs) {
  ASSERT_THAT(RecordHelper(kUmountFuseDcfs), IsOk());
  ASSERT_THAT(syscalls::unlink(kUmountFuse), IsOk());
  ASSERT_THAT(MountDcfs("h1"), Exits(0, _));
  EXPECT_THAT(Umount({"-c", std::string(kMnt)}), Exits(0, _));
  EXPECT_THAT(ReadFileToString(kHelperLog),
              IsOkAndHolds(ContainsRegex("^umount\\.fuse\\.dcfs .*/mnt/m")));
}

TEST_F(CommandLineTest, UmountFuseIsRunWhereItIsInstalled) {
  ASSERT_THAT(RecordHelper(kUmountFuse), IsOk());
  ASSERT_THAT(syscalls::unlink(kUmountFuseDcfs), IsOk());
  ASSERT_THAT(MountDcfs("h2"), Exits(0, _));
  EXPECT_THAT(Umount({std::string(kMnt)}), Exits(0, _));
  EXPECT_THAT(ReadFileToString(kHelperLog),
              IsOkAndHolds(ContainsRegex("^umount\\.fuse .*/mnt/m")));
}

// The helper hands the namespace on and does not wait.
TEST_F(CommandLineTest, UmountInANamespaceUnmounts) {
  ASSERT_THAT(syscalls::unlink(kUmountFuseDcfs), IsOk());
  ASSERT_THAT(MountDcfs("h3"), Exits(0, _));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  EXPECT_THAT(Umount({"-N", "1", std::string(kMnt)}), Exits(0, _));
  EXPECT_THAT(AwaitExit(daemon), IsOk());
}

// By default nothing below a warning is in the journal.
TEST_F(CommandLineTest, TheJournalFollowsTheThreshold) {
  ASSERT_THAT(MountDcfs("quiet"), Exits(0, _));
  EXPECT_THAT(UmountMnt(), Exits(0, _));
  ASSERT_THAT(MountDcfs("loud", "stderrthreshold=0"), Exits(0, _));
  EXPECT_THAT(UmountMnt(), Exits(0, _));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> lines,
                       Journal({"-b", "-t", "dcfs"}));
  EXPECT_THAT(lines, Contains(HasSubstr(CacheOption("loud"))));
  EXPECT_THAT(lines, Each(Not(HasSubstr(CacheOption("quiet")))));
}

// dcfs over the directory that it serves, whose own files stay in reach by a
// native bind made first. The bind is private: the mounts of systemd are
// shared, and the mount of dcfs would propagate to it.
TEST_F(CommandLineTest, OverItsOwnSourceWithABindBeside) {
  ASSERT_THAT(MountWith({"--bind", "/srv/ovsrc", "/srv/ovraw2"}), Exits(0, _));
  ASSERT_THAT(MountWith({"--make-private", "/srv/ovraw2"}), Exits(0, _));
  EXPECT_THAT(MountWith({"-t", "dcfs", "-o", CacheOption("ov2"), "/srv/ovsrc",
                         "/srv/ovsrc"}),
              Exits(0, _));
  EXPECT_THAT(TopAt("/srv/ovsrc"), IsDcfsOf("/srv/ovsrc"));
  EXPECT_THAT(TopAt("/srv/ovraw2"),
              IsOkAndHolds(Field("type", &Mount::type, Not("fuse.dcfs"))));
  EXPECT_THAT(ReadFileToString("/srv/ovsrc/ov.txt"), HoldsText("ov"));
  EXPECT_THAT(ReadFileToString("/srv/ovraw2/ov.txt"), HoldsText("ov"));
  EXPECT_THAT(syscalls::statfs("/srv/ovsrc"), IsOk());
  EXPECT_THAT(Umount({"/srv/ovsrc"}), Exits(0, _));
  EXPECT_THAT(Umount({"/srv/ovraw2"}), Exits(0, _));
  EXPECT_THAT(MountsAt("/srv/ovsrc"), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(MountsAt("/srv/ovraw2"), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(ReadFileToString("/srv/ovsrc/ov.txt"), HoldsText("ov"));
}

// The lines of fstab by mount(8) and fsck(8), without systemd.
using FstabTest = CommandLineTest;

// fsck finds the line, whose type names the checker, and that the options of
// the line. What is after -- is the checker's.
TEST_F(FstabTest, FsckChecksTheCacheOfALine) {
  std::string cache = absl::StrCat(kCaches, "/data.db");
  EXPECT_THAT(Fsck({"/data", "--", "-p"}),
              Exits(0, HasSubstr("no cache database")));
  constexpr size_t kGarbageBytes = 8192;
  ASSERT_THAT(WriteStringToFile(cache, std::string(kGarbageBytes, 'x')),
              IsOk());
  EXPECT_THAT(Fsck({"/data", "--", "-n"}),
              Exits(kFsckUncorrected, HasSubstr("is corrupt")));
  EXPECT_THAT(syscalls::stat(cache), IsOk());
  EXPECT_THAT(Fsck({"/data", "--", "-y"}),
              Exits(kFsckCorrected, HasSubstr("starts cold")));
  EXPECT_THAT(syscalls::stat(cache).status(), FailsWith(ENOENT));
  EXPECT_THAT(Fsck({"/data", "--", "-n"}), Exits(0, _));
  EXPECT_THAT(Fsck({"/mnt/live"}), Exits(0, HasSubstr("no device to check")));
}

// `fsck -A`, which a boot without systemd runs, for a line with a passno.
TEST_F(FstabTest, FsckOfAllChecksADirectorysLine) {
  ASSERT_OK_AND_ASSIGN(std::string fstab, ReadFileToString(kFstab));
  ASSERT_THAT(
      WriteStringToFile(
          kFstab, absl::StrCat("/srv/raw/data /data dcfs ",
                               "x-systemd.requires-mounts-for=/srv/raw/data,",
                               CacheOption("data"), " 0 2\n")),
      IsOk());
  // -N only says what it would run.
  EXPECT_THAT(Fsck({"-A", "-N"}),
              Exits(0, HasSubstr("fsck.dcfs /srv/raw/data")));
  EXPECT_THAT(Fsck({"-A"}), Exits(0, AllOf(HasSubstr("no device to check"),
                                           HasSubstr("cache database"))));
  EXPECT_THAT(WriteStringToFile(kFstab, fstab), IsOk());
}

TEST_F(FstabTest, MountAMountsEachLine) {
  // The type leaves the filesystems of the disks, which are mounted, and the
  // one that is missing: its line of dcfs serves an empty directory.
  ASSERT_THAT(MountWith({"-a", "-t", "dcfs"}), Exits(0, _));
  constexpr size_t kLines = 6;
  EXPECT_THAT(CountDcfsMounts(), IsOkAndHolds(kLines));
  EXPECT_THAT(Daemons(), IsOkAndHolds(SizeIs(kLines)));
  for (std::string_view name :
       {"data", "sub", "live", "xfs", "btrfs", "missing"}) {
    EXPECT_THAT(syscalls::stat(absl::StrCat(kCaches, "/", name, ".db")), IsOk())
        << name;
  }
  EXPECT_THAT(TopAt("/data"), IsDcfsOf("/srv/raw/data"));
  EXPECT_THAT(ReadFileToString("/data/file"), HoldsText("content"));
  EXPECT_THAT(TopAt("/data/sub"), IsDcfsOf(kNestedSource));
  EXPECT_THAT(ReadFileToString("/data/sub/raw.txt"), HoldsText("raw"));
  EXPECT_THAT(TopAt("/mnt/live"), IsDcfsOf(kSource));
  EXPECT_THAT(ReadFileToString("/mnt/live/live.txt"), HoldsText("live"));
  EXPECT_THAT(TopAt("/mnt/xfs"), IsDcfsOf("/srv/raw/xfs"));
  EXPECT_THAT(ReadFileToString("/mnt/xfs/xfs.txt"), HoldsText("xfs content"));
  EXPECT_THAT(TopAt("/mnt/btrfs"), IsDcfsOf("/srv/raw/btrfs"));
  EXPECT_THAT(ReadFileToString("/mnt/btrfs/btrfs.txt"),
              HoldsText("btrfs content"));

  // The line's ro holds for a remount that does not say, and rw by hand wins
  // over it, as with any filesystem.
  EXPECT_THAT(WriteStringToFile("/data/sub/x", ""), FailsWith(EROFS));
  EXPECT_THAT(MountWith({"-o", "remount", "/data/sub"}), Exits(0, _));
  EXPECT_THAT(WriteStringToFile("/data/sub/x", ""), FailsWith(EROFS));
  EXPECT_THAT(MountWith({"-o", "remount,rw", "/data/sub"}), Exits(0, _));
  EXPECT_THAT(WriteStringToFile("/data/sub/x", ""), IsOk());

  for (std::string_view path : {"/data/sub", "/mnt/live", "/mnt/xfs",
                                "/mnt/btrfs", "/mnt/missing", "/data"}) {
    EXPECT_THAT(syscalls::statfs(path), IsOk()) << path;
    EXPECT_THAT(Umount({std::string(path)}), Exits(0, _)) << path;
  }
}

TEST_F(FstabTest, AMountPointAloneTakesTheOptionsOfItsLine) {
  ASSERT_THAT(MountWith({"/data"}), Exits(0, _));
  ASSERT_OK_AND_ASSIGN(Daemon daemon, TheDaemon());
  EXPECT_THAT(TopAt("/data"), IsDcfsOf("/srv/raw/data"));
  EXPECT_THAT(ReadFileToString(absl::StrCat("/proc/", daemon.pid, "/cmdline")),
              IsOkAndHolds(HasSubstr(CacheOption("data"))));
  EXPECT_THAT(MountWith({"-o", "remount,ro", "/data"}), Exits(0, _));
  EXPECT_THAT(TopAt("/data"), HasOption("ro"));
  EXPECT_THAT(MountWith({"/data/sub"}), Exits(0, _));
  EXPECT_THAT(Umount({"-R", "/data"}), Exits(0, _));
}

// The units that the lines without noauto and a disk that is there are.
const std::vector<std::string> &BootUnits() {
  static const absl::NoDestructor<std::vector<std::string>> kUnits(
      {"data.mount", "data-sub.mount", "mnt-live.mount", "mnt-xfs.mount",
       "mnt-btrfs.mount"});
  return *kUnits;
}

absl::StatusOr<Outcome> StartBootUnits() {
  std::vector<std::string> args = {"start"};
  args.insert(args.end(), BootUnits().begin(), BootUnits().end());
  return Systemctl(args);
}

void ExpectActive(const std::vector<std::string> &units) {
  for (const std::string &unit : units) {
    EXPECT_THAT(StateOf(unit), IsOkAndHolds("active")) << unit;
  }
}

// The units of fstab, which each test finds and leaves up. The last leaves
// them to the second boot, with a warm cache.
class SystemdTest : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { ASSERT_THAT(StartBootUnits(), Exits(0, _)); }

  static void TearDownTestSuite() {
    ExpectActive(BootUnits());
    EXPECT_THAT(ListTree("/data"), IsOk());
    EXPECT_THAT(ListTree("/mnt/live"), IsOk());
    EXPECT_THAT(WriteStringToFile(kFirstBootDone, ""), IsOk());
    EXPECT_THAT(RunCommand({"/usr/bin/sync"}), IsOk());
  }

  void TearDown() override {
    EXPECT_THAT(InstallHelpers(), IsOk());
    EXPECT_THAT(StartBootUnits(), Exits(0, _));
  }
};

TEST_F(SystemdTest, AUnitIsTheMountOfItsLine) {
  ExpectActive(BootUnits());
  EXPECT_THAT(Systemctl({"status", "--no-pager", "data.mount"}),
              Exits(0, AllOf(HasSubstr("active (mounted)"),
                             HasSubstr("What: /srv/raw/data"),
                             HasSubstr("Where: /data"))));
  EXPECT_THAT(TopAt("/data"), IsDcfsOf("/srv/raw/data"));
  EXPECT_THAT(ReadFileToString("/data/file"), HoldsText("content"));
}

TEST_F(SystemdTest, AUnitRequiresWhatItIsUnder) {
  EXPECT_THAT(PropertyOf("mnt-live.mount", "RequiresMountsFor"),
              IsOkAndHolds(HasSubstr(kCaches)));
  for (std::string_view property : {"Requires", "After"}) {
    EXPECT_THAT(PropertyOf("data-sub.mount", std::string(property)),
                IsOkAndHolds(HasSubstr("data.mount")));
  }
}

TEST_F(SystemdTest, ADaemonsLogIsItsUnits) {
  EXPECT_THAT(
      Journal({"-t", "dcfs", "_SYSTEMD_UNIT=data.mount"}),
      IsOkAndHolds(Contains(HasSubstr("starting: source=/srv/raw/data "))));
  EXPECT_THAT(Journal({"-t", "dcfs", "_SYSTEMD_UNIT=data-sub.mount"}),
              IsOkAndHolds(Contains(HasSubstr(
                  absl::StrCat("starting: source=", kNestedSource)))));
  EXPECT_THAT(
      Journal({"-b", "-u", "data.mount"}),
      IsOkAndHolds(Contains(HasSubstr("starting: source=/srv/raw/data "))));
}

TEST_F(SystemdTest, AStoppedChildLeavesItsParent) {
  ASSERT_THAT(RecordHelper(kUmountFuseDcfs), IsOk());
  EXPECT_THAT(Systemctl({"stop", "data-sub.mount"}), Exits(0, _));
  EXPECT_THAT(StateOf("data-sub.mount"), IsOkAndHolds(Not("active")));
  ExpectActive({"data.mount"});
  EXPECT_THAT(ReadFileToString("/data/file"), HoldsText("content"));
  EXPECT_THAT(ReadFileToString(kHelperLog),
              IsOkAndHolds(ContainsRegex("^umount\\.fuse\\.dcfs /data/sub")));
}

TEST_F(SystemdTest, AStoppedParentStopsItsChild) {
  EXPECT_THAT(Systemctl({"stop", "data.mount"}), Exits(0, _));
  for (std::string_view unit : {"data.mount", "data-sub.mount"}) {
    EXPECT_THAT(StateOf(std::string(unit)), IsOkAndHolds(Not("active")))
        << unit;
  }
  EXPECT_THAT(MountsAt("/data"), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(MountsAt("/data/sub"), IsOkAndHolds(IsEmpty()));
}

absl::StatusOr<std::vector<pid_t>> DaemonPids() {
  ASSIGN_OR_RETURN(std::vector<Daemon> daemons, Daemons());
  std::vector<pid_t> pids;
  pids.reserve(daemons.size());
  for (const Daemon &daemon : daemons) pids.push_back(daemon.pid);
  return pids;
}

// Where the journal ends now.
absl::StatusOr<std::string> JournalCursor() {
  ASSIGN_OR_RETURN(std::vector<std::string> lines,
                   Journal({"-n", "0", "--show-cursor"}));
  std::string_view cursor;
  if (!lines.empty()) cursor = lines.back();
  if (!absl::ConsumePrefix(&cursor, "-- cursor: ")) {
    return DataLossErrorBuilder() << "journalctl showed no cursor: " << cursor;
  }
  return std::string(cursor);
}

// Restarts /rp and what is mounted in it, by `restart`, which returns when both
// have restarted. A start that failed and was made again is active too: its
// line in the journal shows it.
void ExpectBothRestart(absl::FunctionRef<void()> restart) {
  // systemd allows a unit five starts in ten seconds.
  EXPECT_THAT(Systemctl({"reset-failed", "rp.mount", "rp-c.mount"}),
              Exits(0, _));
  ASSERT_OK_AND_ASSIGN(std::vector<pid_t> before, DaemonPids());
  ASSERT_OK_AND_ASSIGN(std::string cursor, JournalCursor());
  restart();
  ExpectActive({"rp.mount", "rp-c.mount"});
  EXPECT_THAT(ReadFileToString("/rp/c/rc.txt"), HoldsText("rc"));
  ASSERT_OK_AND_ASSIGN(std::vector<pid_t> after, DaemonPids());
  EXPECT_THAT(after, SizeIs(before.size()));
  EXPECT_EQ(absl::c_count_if(after,
                             [&before](pid_t pid) {
                               return !absl::c_linear_search(before, pid);
                             }),
            2);
  EXPECT_THAT(Journal({"--after-cursor", cursor}),
              IsOkAndHolds(Each(AllOf(
                  Not(HoldsInAnyCase("in use")), Not(HoldsInAnyCase("error")),
                  Not(HoldsInAnyCase("failed to mount")),
                  Not(HoldsInAnyCase("failed with result"))))));
}

// On a pair of its own, which no target requires: a restart that failed would
// not take the machine to emergency.target.
TEST_F(SystemdTest, ARestartedParentRestartsItsChild) {
  constexpr int kTimes = 3;
  ASSERT_THAT(Systemctl({"start", "rp-c.mount"}), Exits(0, _));
  for (int i = 0; i < kTimes; ++i) {
    // The child's restart is systemd's own doing: the start waits for it.
    ExpectBothRestart([] {
      EXPECT_THAT(Systemctl({"restart", "rp.mount"}), Exits(0, _));
      EXPECT_THAT(Systemctl({"start", "rp-c.mount"}), Exits(0, _));
    });
    ExpectBothRestart([] {
      EXPECT_THAT(Systemctl({"restart", "rp.mount", "rp-c.mount"}),
                  Exits(0, _));
    });
  }
  EXPECT_THAT(Systemctl({"stop", "rp-c.mount", "rp.mount"}), Exits(0, _));
}

// /data is a mount that local-fs.target requires.
TEST_F(SystemdTest, ARequiredMountRestarts) {
  EXPECT_THAT(Systemctl({"restart", "data.mount", "data-sub.mount"}),
              Exits(0, _));
  ExpectActive({"data.mount", "data-sub.mount"});
  EXPECT_THAT(ReadFileToString("/data/sub/raw.txt"), HoldsText("raw"));
}

TEST_F(SystemdTest, AFailedStartFailsTheUnitWithTheReason) {
  EXPECT_THAT(Systemctl({"start", "mnt-fail.mount"}), Exits(Not(0), _));
  EXPECT_THAT(StateOf("mnt-fail.mount"), IsOkAndHolds("failed"));
  EXPECT_THAT(Journal({"-u", "mnt-fail.mount"}),
              IsOkAndHolds(Contains(HasSubstr("bogus"))));
}

// The native bind recipe (dcfs(8), "The bind form and the native bind
// recipe"): the filesystem at a raw path, here a bind of a directory in its
// place, and dcfs where the consumers look, with the raw path as its source.
TEST_F(SystemdTest, ARawPathIsMountedFirstAndStaysInReach) {
  ASSERT_THAT(Systemctl({"start", "srv-ov.mount"}), Exits(0, _));
  EXPECT_THAT(TopAt("/srv/ov"), IsDcfsOf("/srv/ovraw"));
  EXPECT_THAT(TopAt("/srv/ovraw"),
              IsOkAndHolds(Field("type", &Mount::type, Not("fuse.dcfs"))));
  EXPECT_THAT(ReadFileToString("/srv/ov/ov.txt"), HoldsText("ov"));
  EXPECT_THAT(ReadFileToString("/srv/ovraw/ov.txt"), HoldsText("ov"));
  constexpr std::string_view kActive = "ActiveEnterTimestampMonotonic";
  ASSERT_OK_AND_ASSIGN(uint64_t raw,
                       TimeOf("srv-ovraw.mount", std::string(kActive)));
  ASSERT_OK_AND_ASSIGN(uint64_t served,
                       TimeOf("srv-ov.mount", std::string(kActive)));
  EXPECT_GT(raw, 0U);
  EXPECT_LE(raw, served);
  // dcfs keeps it busy.
  EXPECT_THAT(Umount({"/srv/ovraw"}), Exits(Not(0), HasSubstr("busy")));
  EXPECT_THAT(MountsAt("/srv/ovraw"), IsOkAndHolds(SizeIs(1)));
  EXPECT_THAT(Systemctl({"stop", "srv-ov.mount", "srv-ovraw.mount"}),
              Exits(0, _));
}

// What the first boot left, as systemd brought it up.

// First: the job waits for the device for ten minutes. The test, which starts
// after multi-user.target, did not wait for it.
TEST(SecondBootTest, ANofailMountThatIsMissingDoesNotHoldTheBoot) {
  EXPECT_THAT(Systemctl({"list-jobs", "--no-pager"}),
              Exits(0, HasSubstr("mnt-missing.mount")));
  EXPECT_THAT(StateOf("mnt-missing.mount"), IsOkAndHolds(Not("active")));
  EXPECT_THAT(MountsAt("/mnt/missing"), IsOkAndHolds(IsEmpty()));
}

// Before a test that looks at the files: the first look at them reaches dcfs,
// because the kernel has nothing cached, and dcfs answers from its database.
TEST(SecondBootTest, TheCacheSurvived) {
  ASSERT_THAT(syscalls::stat(kFirstBootDone), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string device, syscalls::readlink(kDisk));
  auto requests = [&device] {
    return RequestsOfQuietDisk(absl::StripPrefix(device, "/dev/"), [] {
      return ReadFileToString("/proc/diskstats");
    });
  };
  ASSERT_OK_AND_ASSIGN(DiskRequests before, requests());
  EXPECT_THAT(ListTree("/data"), IsOk());
  ASSERT_OK_AND_ASSIGN(DiskRequests after, requests());
  EXPECT_EQ(after.reads, before.reads);
}

TEST(SecondBootTest, TheMountsOfFstabCameBackInOrder) {
  ExpectActive(BootUnits());
  for (std::string_view path :
       {"/data", "/data/sub", "/mnt/live", "/mnt/xfs", "/mnt/btrfs"}) {
    EXPECT_THAT(TopAt(path),
                IsOkAndHolds(Field("type", &Mount::type, "fuse.dcfs")))
        << path;
  }
  EXPECT_THAT(TopAt("/data"), IsDcfsOf("/srv/raw/data"));
  EXPECT_THAT(ReadFileToString("/data/file"), HoldsText("content"));
  constexpr std::string_view kActive = "ActiveEnterTimestampMonotonic";
  ASSERT_OK_AND_ASSIGN(uint64_t parent,
                       TimeOf("data.mount", std::string(kActive)));
  ASSERT_OK_AND_ASSIGN(uint64_t child,
                       TimeOf("data-sub.mount", std::string(kActive)));
  EXPECT_GT(parent, 0U);
  EXPECT_GT(child, parent);
}

// systemd's generator makes a systemd-fsck@ unit for a line with a passno if
// its source is a device: the disk's line has one, which has run, and the line
// of dcfs over a directory has none.
TEST(SecondBootTest, SystemdChecksTheDiskAndNotTheDirectory) {
  auto unit = [](std::string_view source) {
    return LineOf(
        "/usr/bin/systemd-escape",
        {"-p", "--template=systemd-fsck@.service", std::string(source)});
  };
  constexpr std::string_view kEnded = "ExecMainExitTimestampMonotonic";
  ASSERT_OK_AND_ASSIGN(std::string uuid, UuidOf(kDisk));
  ASSERT_OK_AND_ASSIGN(std::string disk,
                       unit(absl::StrCat("/dev/disk/by-uuid/", uuid)));
  EXPECT_THAT(TimeOf(disk, std::string(kEnded)), IsOkAndHolds(testing::Gt(0U)));
  ASSERT_OK_AND_ASSIGN(std::string directory, unit("/srv/raw/data"));
  EXPECT_THAT(TimeOf(directory, std::string(kEnded)), IsOkAndHolds(0U));
  EXPECT_THAT(Journal({"-u", directory}),
              IsOkAndHolds(Each(Not(HasSubstr("fsck.dcfs")))));
}

// The stop of a unit returns when the daemon has exited, so the SIGTERM that
// systemd sends to all at the end finds none.
TEST(SecondBootTest, EachDaemonHadShutDownCleanly) {
  auto count = [](const std::vector<std::string> &lines,
                  std::string_view what) {
    return absl::c_count_if(lines, [what](std::string_view line) {
      return absl::StrContains(line, what);
    });
  };
  int64_t units = static_cast<int64_t>(BootUnits().size());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> first,
                       Journal({"-b", "-1", "-t", "dcfs"}));
  EXPECT_THAT(count(first, "shutdown: clean"), Ge(units));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> second,
                       Journal({"-b", "0", "-t", "dcfs"}));
  EXPECT_THAT(count(second, "recovery: the last run ended cleanly"), Ge(units));
  EXPECT_EQ(count(second, "did not shut down cleanly"), 0);
}

// Runs the tests of this boot.
int RunBoot() {
  absl::StatusOr<std::string> words = ReadFileToString("/proc/cmdline");
  if (!words.ok()) {
    absl::PrintF("%s\n", words.status().ToString());
    return 1;
  }
  if (absl::StrContains(*words, "dcfs_boot=1 ")) {
    GTEST_FLAG_SET(filter, "-SecondBootTest.*");
    ::testing::AddGlobalTestEnvironment(new FirstBoot);
  } else {
    GTEST_FLAG_SET(filter, "MachineTest.*:SecondBootTest.*");
  }
  int failed = RUN_ALL_TESTS();
  if (failed != 0) {
    // What the console does not show.
    LogIfFailed(
        RunCommand({"/usr/bin/journalctl", "--no-pager", "-b", "-n", "60"}),
        "the journal of the failure");
  }
  return failed;
}

}  // namespace
}  // namespace dcfs

int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *> args = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::string_view name = args.front();
  name.remove_prefix(name.rfind('/') + 1);
  if (absl::StartsWith(name, "umount.fuse")) {
    absl::Status status = dcfs::RecordAndBecomeHelper(
        name, std::vector<std::string>(args.begin(), args.end()));
    absl::PrintF("%s\n", status.ToString());
    return 1;
  }
  ::testing::InitGoogleMock(&argc, argv);
  return dcfs::RunBoot();
}
