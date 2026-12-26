// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/guest.h"

#include <fcntl.h>
#include <linux/fs.h>
#include <sys/mount.h>
// include-cleaner looks for SIGKILL in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <signal.h>
// include-cleaner looks for SEEK_SET in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdio.h>
// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/crc/crc32c.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/strings/substitute.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/testonly/status_wire.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/flush_devices.h"

namespace dcfs {
namespace {

absl::StatusOr<int> Wait(pid_t pid) {
  int wait_status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(pid, &wait_status, 0).status());
  return wait_status;
}

absl::Status WriteFully(const FileDescriptor &fd, std::string_view data) {
  while (!data.empty()) {
    ASSIGN_OR_RETURN(size_t n, BackingWrite(fd, data.data(), data.size()));
    data.remove_prefix(n);
  }
  return absl::OkStatus();
}

char TypeLetter(mode_t mode) {
  switch (mode & S_IFMT) {
    case S_IFREG:
      return 'f';
    case S_IFDIR:
      return 'd';
    case S_IFLNK:
      return 'l';
    case S_IFIFO:
      return 'p';
    case S_IFSOCK:
      return 's';
    case S_IFCHR:
      return 'c';
    default:
      return 'b';
  }
}

enum class MountWait { kMounted, kDaemonExited };

// Whether a mount of type `type` at `mountpoint` is in the table that `mounts`
// (an open /proc/self/mounts) reads, or the process `pidfd` is of exits first.
// The type is matched too: the mount point may be a mount already. The
// daemon's exit is the event to wait on, not a timer. poll(2) on
// /proc/self/mounts reports POLLPRI|POLLERR when the mount table changed since
// the open or the last report (fs/proc_namespace.c:32 (Linux v7.3-rc7); the
// open records the table's event count, fs/proc_namespace.c:272).
absl::StatusOr<MountWait> WaitForMount(const FileDescriptor &mounts,
                                       const FileDescriptor &pidfd,
                                       std::string_view mountpoint,
                                       std::string_view type) {
  // proc_pid_mounts(5): the spec, the mount point, the type.
  std::string needle = absl::StrCat(" ", mountpoint, " ", type, " ");
  for (;;) {
    RETURN_IF_ERROR(BackingLseek(mounts, 0, SEEK_SET).status());
    ASSIGN_OR_RETURN(std::string table, ReadAllFromBacking(mounts));
    if (absl::StrContains(table, needle)) return MountWait::kMounted;
    syscalls::PollEntry fds[2] = {{.fd = mounts, .events = POLLPRI | POLLERR},
                                  {.fd = pidfd, .events = POLLIN}};
    RETURN_IF_ERROR(syscalls::poll(fds, absl::InfiniteDuration()).status());
    if ((fds[1].revents & POLLIN) != 0) return MountWait::kDaemonExited;
  }
}

absl::Status SetIdentity(const Identity &as) {
  RETURN_IF_ERROR(syscalls::setresgid(as.gid, as.gid, as.gid));
  RETURN_IF_ERROR(syscalls::setgroups(as.groups));
  return syscalls::setresuid(as.uid, as.uid, as.uid);
}

absl::StatusOr<std::string> RunAs(
    absl::FunctionRef<absl::StatusOr<std::string>()> fn,
    absl::optional_ref<const Identity> as) {
  if (as.has_value()) {
    RETURN_IF_ERROR(SetIdentity(*as)) << "the child could not become the user";
  }
  return fn();
}

// 'R' and the value, or 'F' and the serialized Status.
std::string EncodeChildResult(const absl::StatusOr<std::string> &res) {
  if (res.ok()) return absl::StrCat("R", *res);
  return absl::StrCat("F", SerializeStatus(res.status()));
}

absl::StatusOr<std::string> DecodeChildMessage(std::string_view got) {
  if (got.empty()) {
    return InternalErrorBuilder()
           << "The child exited without producing an answer";
  }
  std::string_view payload = got.substr(1);
  if (got.front() == 'R') return std::string(payload);
  RET_CHECK_EQ(got.front(), 'F') << "a child's answer starts with R or F";
  ASSIGN_OR_RETURN(absl::Status status, ParseStatus(payload));
  return status;
}

// In the child, where there is nobody to tell: a failed write is a child that
// died, which the parent reports.
[[noreturn]] void RunChild(const FileDescriptor &write_fd,
                           absl::FunctionRef<absl::StatusOr<std::string>()> fn,
                           absl::optional_ref<const Identity> as) {
  // chosen: a nonzero status. InChild checks only that the child exited 0,
  // and reports the status it did exit with.
  constexpr int kExitAnswerLost = 112;
  if (!WriteFully(write_fd, EncodeChildResult(RunAs(fn, as))).ok()) {
    syscalls::_exit(kExitAnswerLost);
  }
  syscalls::_exit(0);
}

}  // namespace

absl::StatusOr<std::string> InChild(
    absl::FunctionRef<absl::StatusOr<std::string>()> fn,
    absl::optional_ref<const Identity> as) {
  ASSIGN_OR_RETURN(auto ends, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  auto &[parent_end, child_end] = ends;
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) RunChild(child_end, fn, as);
  // On an early return the child is killed and reaped, so none outlives the
  // call.
  absl::Cleanup reap = [pid] {
    syscalls::kill(pid, SIGKILL).IgnoreError();
    Wait(pid).status().IgnoreError();
  };
  {
    // With the child's end closed here, the parent's read ends at the child's
    // exit.
    FileDescriptor closing = std::move(child_end);
  }
  ASSIGN_OR_RETURN(std::string got, ReadAllFromBacking(parent_end));
  ASSIGN_OR_RETURN(int wait_status, Wait(pid));
  std::move(reap).Cancel();
  if (!WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0) {
    return InternalErrorBuilder()
           << "The child " << DescribeWaitStatus(wait_status)
           << " before its function returned";
  }
  return DecodeChildMessage(got);
}

DcfsMount::DcfsMount(MountSpec spec, pid_t pid, std::string log_path,
                     FileDescriptor log_reader)
    : spec_(std::move(spec)),
      pid_(pid),
      log_path_(std::move(log_path)),
      log_reader_(std::move(log_reader)) {}

absl::Status DcfsMount::CloseLog() { return log_reader_.Close(); }

// NOLINTNEXTLINE(bugprone-exception-escape): dcfs does not use exceptions
DcfsMount::~DcfsMount() {
  // Every step runs, whatever the one before it did.
  if (pid_.has_value()) {
    if (absl::Status s = syscalls::kill(*pid_, SIGKILL); !s.ok()) {
      LOG(ERROR) << "Cleaning up the dcfs mount on " << spec_.mountpoint << ": "
                 << s;
    }
    if (absl::Status s = Wait(*pid_).status(); !s.ok()) {
      LOG(ERROR) << "Cleaning up the dcfs mount on " << spec_.mountpoint << ": "
                 << s;
    }
    if (absl::Status s = RunCommand({"/bin/umount", "-l", spec_.mountpoint});
        !s.ok()) {
      LOG(ERROR) << "Cleaning up the dcfs mount on " << spec_.mountpoint << ": "
                 << s;
    }
  }
  if (absl::Status s = syscalls::unlink(log_path_); !s.ok()) {
    LOG(ERROR) << "Cleaning up the dcfs mount on " << spec_.mountpoint << ": "
               << s;
  }
}

absl::StatusOr<std::unique_ptr<DcfsMount> absl_nonnull> DcfsMount::Spawn(
    MountSpec spec) {
  // A path as the daemon sees it: below its root, if it has one.
  auto inside = [&spec](const std::string &path) {
    return std::string(absl::StripPrefix(path, spec.root));
  };
  std::string options = absl::StrCat("dcfs.cache_db=", inside(spec.cache_db),
                                     spec.foreground ? ",dcfs.foreground" : "");
  for (const std::string &flag : spec.flags) {
    absl::StrAppend(&options, ",dcfs.", flag);
  }
  for (const std::string &flag : spec.generic_flags) {
    absl::StrAppend(&options, ",", flag);
  }
  std::vector<std::string> argv = spec.run_under;
  if (argv.empty()) argv.emplace_back("mount.dcfs");
  argv.insert(argv.end(), spec.helper_flags.begin(), spec.helper_flags.end());
  argv.emplace_back("-o");
  argv.push_back(std::move(options));
  argv.push_back(inside(spec.source));
  argv.push_back(inside(spec.mountpoint));
  std::string program =
      spec.run_under.empty() ? std::string(kDcfsBinary) : spec.run_under[0];

  return Spawn(std::move(spec), program, argv);
}

absl::StatusOr<std::unique_ptr<DcfsMount> absl_nonnull> DcfsMount::Spawn(
    MountSpec spec, const std::string &program,
    std::span<const std::string> argv) {
  std::string log_path = "/tmp/dcfs-XXXXXX";
  ASSIGN_OR_RETURN(FileDescriptor log, syscalls::mkstemp(log_path));
  absl::Cleanup remove_log = [&log_path] {
    syscalls::unlink(log_path).IgnoreError();
  };
  // With log_to_socket the daemon's output goes to a socket whose other end
  // this object keeps (CloseLog); the file stays empty.
  FileDescriptor log_reader;
  FileDescriptor log_writer;
  if (spec.log_to_socket) {
    ASSIGN_OR_RETURN(auto ends, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    log_reader = std::move(ends.first);
    log_writer = std::move(ends.second);
  }
  const FileDescriptor &daemon_output = spec.log_to_socket ? log_writer : log;
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    if (!syscalls::dup2(daemon_output, STDOUT_FILENO).ok() ||
        !syscalls::dup2(daemon_output, STDERR_FILENO).ok() ||
        (!spec.root.empty() &&
         (!syscalls::chroot(spec.root).ok() || !syscalls::chdir("/").ok()))) {
      syscalls::_exit(kExitSetupFailed);
    }
    syscalls::execv(program, argv).IgnoreError();
    syscalls::_exit(kExitExecFailed);
  }
  std::move(remove_log).Cancel();
  return std::unique_ptr<DcfsMount>(new DcfsMount(
      std::move(spec), pid, std::move(log_path), std::move(log_reader)));
}

absl::StatusOr<std::unique_ptr<DcfsMount> absl_nonnull> DcfsMount::Start(
    MountSpec spec) {
  // The table is opened, not read, before the daemon starts: the open records
  // the table's event count, so a mount that happens after it is reported by
  // the poll in WaitForMount, whatever the daemon does in between. That
  // ordering is what makes the wait race-free.
  ASSIGN_OR_RETURN(FileDescriptor mounts,
                   syscalls::open("/proc/self/mounts", O_RDONLY));
  ASSIGN_OR_RETURN(std::unique_ptr<DcfsMount> daemon, Spawn(std::move(spec)));
  return AwaitServing(std::move(daemon), mounts, "fuse.dcfs");
}

absl::StatusOr<std::unique_ptr<DcfsMount> absl_nonnull> DcfsMount::StartProgram(
    const std::string &program, const std::vector<std::string> &argv,
    std::string_view type, std::string mountpoint) {
  // Opened before the daemon starts, as in Start().
  ASSIGN_OR_RETURN(FileDescriptor mounts,
                   syscalls::open("/proc/self/mounts", O_RDONLY));
  MountSpec spec;
  spec.mountpoint = std::move(mountpoint);
  ASSIGN_OR_RETURN(std::unique_ptr<DcfsMount> daemon,
                   Spawn(std::move(spec), program, argv));
  return AwaitServing(std::move(daemon), mounts, type);
}

absl::StatusOr<std::unique_ptr<DcfsMount> absl_nonnull> DcfsMount::AwaitServing(
    std::unique_ptr<DcfsMount> absl_nonnull daemon,
    const FileDescriptor &mounts, std::string_view type) {
  ASSIGN_OR_RETURN(pid_t pid, daemon->Running());
  ASSIGN_OR_RETURN(FileDescriptor pidfd, syscalls::pidfd_open(pid));
  ASSIGN_OR_RETURN(MountWait waited,
                   WaitForMount(mounts, pidfd, daemon->spec_.mountpoint, type));
  if (waited == MountWait::kMounted) {
    // The mount is in the table before the daemon serves it, from
    // fs/fuse/inode.c:fuse_fill_super, which sends FUSE_INIT without waiting
    // for its answer (Linux v7.3-rc7).
    RETURN_IF_ERROR(StatTopmostRoot(daemon->spec_.mountpoint));
    return daemon;
  }
  ASSIGN_OR_RETURN(int wait_status, Wait(pid));
  daemon->pid_.reset();
  return daemon->DaemonEnded(
      wait_status, absl::StrCat("without mounting ", daemon->spec_.mountpoint));
}

absl::StatusOr<pid_t> DcfsMount::Running() const {
  if (!pid_.has_value()) {
    return FailedPreconditionErrorBuilder()
           << "The dcfs daemon of " << spec_.mountpoint
           << " was already unmounted or crashed";
  }
  return *pid_;
}

absl::Status DcfsMount::Alive() const {
  ASSIGN_OR_RETURN(pid_t pid, Running());
  ASSIGN_OR_RETURN(syscalls::WaitIdResult ended,
                   syscalls::waitid(pid, WEXITED | WNOHANG | WNOWAIT));
  if (ended.pid == 0) return absl::OkStatus();
  // The wait status waitpid(2) would have stored (wait(2)): the exit status in
  // the second byte, or the signal in the low seven bits.
  constexpr int kExitStatusShift = 8;
  constexpr int kSignalMask = 0x7f;
  int wait_status = ended.code == CLD_EXITED ? ended.status << kExitStatusShift
                                             : ended.status & kSignalMask;
  return DaemonEnded(wait_status, "before the check that it was running");
}

absl::Status DcfsMount::DaemonEnded(int wait_status,
                                    std::string_view when) const {
  absl::StatusOr<std::string> log = Log();
  return InternalErrorBuilder()
         << "dcfs " << DescribeWaitStatus(wait_status) << " " << when
         << "; its stderr: "
         << (log.ok() ? *log : absl::StrCat("unreadable (", log.status(), ")"));
}

absl::Status DcfsMount::Unmount() {
  ASSIGN_OR_RETURN(pid_t pid, Running());
  RETURN_IF_ERROR(RunCommand({"/bin/umount", spec_.mountpoint}));
  ASSIGN_OR_RETURN(int wait_status, Wait(pid));
  pid_.reset();
  if (!WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0) {
    return DaemonEnded(wait_status, "at unmount");
  }
  return absl::OkStatus();
}

absl::Status DcfsMount::Kill() const {
  ASSIGN_OR_RETURN(pid_t pid, Running());
  return syscalls::kill(pid, SIGKILL);
}

absl::Status DcfsMount::Stop() const {
  ASSIGN_OR_RETURN(pid_t pid, Running());
  RETURN_IF_ERROR(syscalls::kill(pid, SIGSTOP));
  return syscalls::waitid(pid, WSTOPPED).status();
}

absl::Status DcfsMount::Continue() const {
  ASSIGN_OR_RETURN(pid_t pid, Running());
  return syscalls::kill(pid, SIGCONT);
}

absl::StatusOr<int> DcfsMount::Reap() {
  ASSIGN_OR_RETURN(pid_t pid, Running());
  ASSIGN_OR_RETURN(int wait_status, Wait(pid));
  pid_.reset();
  return wait_status;
}

absl::Status DcfsMount::Crash() {
  RETURN_IF_ERROR(Kill());
  RETURN_IF_ERROR(Reap().status());
  return RunCommand({"/bin/umount", "-l", spec_.mountpoint});
}

absl::StatusOr<std::string> DcfsMount::Log() const {
  return ReadFileToString(log_path_);
}

absl::Status StatTopmostRoot(std::string_view mountpoint) {
  // A walk of "/" starts at the process's root dentry and stops there
  // (fs/namei.c:path_init and nd_jump_root; link_path_walk returns at once
  // when nothing follows the slashes), so it never enters a mount stacked on
  // that root. ".." from the root stays at it, but through step_into and so
  // handle_mounts, which follows the mounts on it to the topmost
  // (fs/namei.c:handle_dots, follow_dotdot's in_root). Any other path ends
  // with a step into its last component, through handle_mounts too.
  // Linux v7.3-rc7.
  std::string_view walked = mountpoint == "/" ? "/.." : mountpoint;
  return syscalls::stat(walked).status();
}

std::string TestTmp() {
  return std::string(absl::StripSuffix(::testing::TempDir(), "/"));
}

absl::Status Mkdir(std::string_view path) {
  // chosen: the mode of a test directory. umask(2) leaves 0755 as it is under
  // the usual umask 022.
  constexpr mode_t kDirMode = 0755;
  return syscalls::mkdir(path, kDirMode);
}

absl::Status WriteFile(std::string_view path, std::string_view contents) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644));
  return WriteFully(fd, contents);
}

absl::StatusOr<QuietWriteback> QuietWriteback::Pin() {
  // guest/init's values (set_sysctl), the quiet kernel's.
  constexpr std::pair<std::string_view, std::string_view> kQuiet[] = {
      {"/proc/sys/vm/dirty_writeback_centisecs", "0"},
      {"/proc/sys/vm/dirty_expire_centisecs", "8640000"},
  };
  QuietWriteback pin;
  for (const auto &[path, value] : kQuiet) {
    ASSIGN_OR_RETURN(std::string before, ReadFileToString(path));
    RETURN_IF_ERROR(WriteFile(path, value));
    pin.saved_.emplace_back(path, std::move(before));
  }
  return pin;
}

std::vector<std::string> DirtyPinProblems(std::string_view root) {
  // UmlExtKernelWords's values (test/qemu/uml_verdict.cc).
  constexpr std::string_view kBytes = "20971520";
  constexpr std::string_view kBackgroundBytes = "10485760";
  absl::StatusOr<std::string> cmdline =
      ReadFileToString(absl::StrCat(root, "/proc/cmdline"));
  if (!cmdline.ok()) return {absl::StrCat("/proc/cmdline: ", cmdline.status())};
  std::string words =
      absl::StrCat(" ", absl::StripAsciiWhitespace(*cmdline), " ");
  bool pinned = absl::StrContains(words, " time-travel=ext:") &&
                !absl::StrContains(words, " dcfs_noisy=1 ");
  std::vector<std::string> problems;
  for (const auto &[name, want] :
       {std::pair<std::string_view, std::string_view>{"dirty_bytes", kBytes},
        {"dirty_background_bytes", kBackgroundBytes}}) {
    absl::StatusOr<std::string> got =
        ReadFileToString(absl::StrCat(root, "/proc/sys/vm/", name));
    std::string value = got.ok() ? std::string(absl::StripAsciiWhitespace(*got))
                                 : got.status().ToString();
    if (value != (pinned ? want : "0")) {
      problems.push_back(absl::StrCat("vm.", name, " reads '", value,
                                      "', want '", pinned ? want : "0", "'"));
    }
  }
  return problems;
}

namespace {

// BDI_RATIO_SCALE of include/linux/backing-dev.h (Linux v6.12.122 and v7.3.9):
// min_ratio_fine is in 1/BDI_RATIO_SCALE of a percent.
constexpr uint64_t kBdiRatioScale = 10000;
// chosen: the kernel refuses a sum of 100 percent or more, so the disks share
// two fifths: kernel_facts_sync_calls_test's 50 for the FUSE mount still fits,
// and each of two disks has 20 percent, 383 of the 1916 pages of the QEMU
// guest's background threshold, above the 256 pages quiet_kernel_test dirties.
constexpr uint64_t kReservedPercent = 40;

// The "major:minor" of each disk of /sys/block with a size, in name order: a
// loop device with nothing attached or a ram disk with no size has no pages
// to hold, and would only thin the shares.
absl::StatusOr<std::vector<std::string>> SizedDisks(std::string_view root) {
  ASSIGN_OR_RETURN(std::vector<std::string> names,
                   ListDirectory(absl::StrCat(root, "/sys/block")));
  std::vector<std::string> devices;
  for (const std::string &name : names) {
    std::string dir = absl::StrCat(root, "/sys/block/", name);
    absl::StatusOr<std::string> size = ReadFileToString(dir + "/size");
    absl::StatusOr<std::string> dev = ReadFileToString(dir + "/dev");
    if (!size.ok() || !dev.ok() || absl::StripAsciiWhitespace(*size) == "0") {
      continue;
    }
    devices.emplace_back(absl::StripAsciiWhitespace(*dev));
  }
  return devices;
}

std::string ShareOf(size_t disks) {
  return absl::StrCat(kReservedPercent * kBdiRatioScale / disks);
}

}  // namespace

absl::StatusOr<bool> LacksWritebackFloor(std::string_view root) {
  ASSIGN_OR_RETURN(
      std::string release,
      ReadFileToString(absl::StrCat(root, "/proc/sys/kernel/osrelease")));
  std::vector<std::string_view> parts = absl::StrSplit(
      absl::StripAsciiWhitespace(release), absl::ByAnyChar(".-"));
  int major = 0;
  int minor = 0;
  if (parts.size() < 2 || !absl::SimpleAtoi(parts[0], &major) ||
      !absl::SimpleAtoi(parts[1], &minor)) {
    return absl::InvalidArgumentError(
        absl::StrCat("kernel release '", absl::StripAsciiWhitespace(release),
                     "' is not MAJOR.MINOR..."));
  }
  // The floor is in 6.18 (mm/page-writeback.c, v6.18.68) and 7.3.9.
  constexpr int kFloorMajor = 6;
  constexpr int kFloorMinor = 18;
  return major < kFloorMajor || (major == kFloorMajor && minor < kFloorMinor);
}

absl::Status ReserveDiskWriteback(std::string_view root) {
  ASSIGN_OR_RETURN(bool lacks, LacksWritebackFloor(root));
  if (!lacks) return absl::OkStatus();
  ASSIGN_OR_RETURN(std::vector<std::string> devices, SizedDisks(root));
  if (devices.empty()) return absl::OkStatus();
  std::string share = ShareOf(devices.size());
  for (const std::string &dev : devices) {
    RETURN_IF_ERROR(WriteFile(
        absl::StrCat(root, "/sys/class/bdi/", dev, "/min_ratio_fine"), share));
  }
  return absl::OkStatus();
}

std::vector<std::string> DiskWritebackProblems(std::string_view root) {
  absl::StatusOr<bool> lacks = LacksWritebackFloor(root);
  if (!lacks.ok()) return {absl::StrCat("osrelease: ", lacks.status())};
  absl::StatusOr<std::vector<std::string>> devices = SizedDisks(root);
  if (!devices.ok()) return {absl::StrCat("/sys/block: ", devices.status())};
  if (devices->empty()) return {"no disk with a size under /sys/block"};
  std::vector<std::string> problems;
  for (const std::string &dev : *devices) {
    std::string path =
        absl::StrCat(root, "/sys/class/bdi/", dev, "/min_ratio_fine");
    absl::StatusOr<std::string> got = ReadFileToString(path);
    std::string value = got.ok() ? std::string(absl::StripAsciiWhitespace(*got))
                                 : got.status().ToString();
    std::string want = *lacks ? ShareOf(devices->size()) : "0";
    if (value != want) {
      problems.push_back(
          absl::StrCat(path, " reads '", value, "', want '", want, "'"));
    }
  }
  return problems;
}

QuietWriteback::~QuietWriteback() {
  for (const auto &[path, value] : saved_) {
    absl::Status restored = WriteFile(path, value);
    LOG_IF(WARNING, !restored.ok())
        << "putting back " << path << ": " << restored;
  }
}

absl::StatusOr<std::vector<std::string>> Snapshot(std::string_view dir) {
  ASSIGN_OR_RETURN(std::vector<std::string> paths, ListTree(dir));
  std::vector<std::string> lines;
  lines.reserve(paths.size());
  for (const std::string &path : paths) {
    ASSIGN_OR_RETURN(struct stat st,
                     BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
    std::string line = absl::Substitute(
        "./$0 $1 $2 $3 $4",
        EscapeBytes(absl::StripPrefix(path, absl::StrCat(dir, "/"))),
        TypeLetter(st.st_mode), st.st_size,
        absl::StrFormat("%o", st.st_mode & kModeBits), st.st_nlink);
    if (S_ISREG(st.st_mode)) {
      ASSIGN_OR_RETURN(std::string contents, ReadFileToString(path));
      absl::StrAppend(&line, " ", absl::ComputeCrc32c(contents));
    }
    lines.push_back(std::move(line));
  }
  absl::c_sort(lines);
  return lines;
}

absl::Status CompareTrees(std::string_view a, std::string_view b) {
  ASSIGN_OR_RETURN(std::vector<std::string> left, Snapshot(a));
  ASSIGN_OR_RETURN(std::vector<std::string> right, Snapshot(b));
  std::vector<std::string> only_left;
  std::vector<std::string> only_right;
  absl::c_set_difference(left, right, std::back_inserter(only_left));
  absl::c_set_difference(right, left, std::back_inserter(only_right));
  if (only_left.empty() && only_right.empty()) return absl::OkStatus();
  return InternalErrorBuilder()
         << "The trees differ ('<' only in " << a << ", '>' only in " << b
         << "):\n< " << absl::StrJoin(only_left, "\n< ") << "\n> "
         << absl::StrJoin(only_right, "\n> ");
}

absl::StatusOr<uint64_t> CgroupReadRequests(std::string_view io_stat,
                                            unsigned major, unsigned minor) {
  std::string device = absl::StrCat(major, ":", minor);
  for (std::string_view line :
       absl::StrSplit(io_stat, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    if (fields.empty() || fields[0] != device) continue;
    for (std::string_view field : fields) {
      uint64_t requests = 0;
      if (absl::ConsumePrefix(&field, "rios=") &&
          absl::SimpleAtoi(field, &requests)) {
        return requests;
      }
    }
    return InternalErrorBuilder()
           << "No rios field in the io.stat line '" << line << "'";
  }
  return 0;
}

// The cgroup guest/init makes ($COST_CGROUP there) and starts the test binary
// and the daemon in.
constexpr std::string_view kCostCgroup = "/sys/fs/cgroup/dcfs";

absl::StatusOr<uint64_t> CostCgroupReadRequests(std::string_view device) {
  std::string node_path = device.starts_with('/')
                              ? std::string(device)
                              : absl::StrCat("/dev/", device);
  ASSIGN_OR_RETURN(struct stat node, syscalls::stat(node_path));
  ASSIGN_OR_RETURN(std::string io_stat,
                   ReadFileToString(absl::StrCat(kCostCgroup, "/io.stat")));
  return CgroupReadRequests(io_stat, major(node.st_rdev), minor(node.st_rdev));
}

absl::Status DropCaches(std::string_view backing_dir) {
  ASSIGN_OR_RETURN(FileDescriptor dir, BackingOpenat(DirFd::kCwd, backing_dir,
                                                     O_RDONLY | O_DIRECTORY));
  RETURN_IF_ERROR(BackingSyncfs(dir));
  return DropKernelCaches();
}

absl::Status FlushBlockDeviceBuffers() {
  ASSIGN_OR_RETURN(std::string version,
                   ReadFileToString("/proc/sys/kernel/version"));
  if (KernelIsSmp(version)) return absl::OkStatus();
  ASSIGN_OR_RETURN(std::string mountinfo,
                   ReadFileToString("/proc/self/mountinfo"));
  // A device-mapper device has a dm directory in sysfs.
  auto is_device_mapper = [](std::string_view major_minor) {
    return syscalls::stat(absl::StrCat("/sys/dev/block/", major_minor, "/dm"))
        .ok();
  };
  for (const std::string &path : DevicesToFlush(mountinfo, is_device_mapper)) {
    ASSIGN_OR_RETURN(FileDescriptor device,
                     BackingOpenat(DirFd::kCwd, path, O_RDONLY));
    RETURN_IF_ERROR(BackingIoctl<BLKFLSBUF>(device, 0).status());
  }
  return absl::OkStatus();
}

absl::Status DropKernelCaches() {
  RETURN_IF_ERROR(FlushBlockDeviceBuffers());
  ASSIGN_OR_RETURN(
      FileDescriptor caches,
      BackingOpenat(DirFd::kCwd, "/proc/sys/vm/drop_caches", O_WRONLY));
  return BackingWrite(caches, "3", 1).status();
}

// Omits daemon quiescence (guest/lib.sh:quiesce_daemon): DropCachesQuiesced
// operates on the backing directory without a daemon reference; lib.sh's
// quiesce_daemon relies on a sleep-polling loop (sleep 0.1) watching
// /proc/$PID/status context switches; under docs/rules/style/no-timers.md,
// timers and sleep polling loops are banned in C++ helpers. The daemon's
// handling of the FORGETs the drop makes the kernel send is awaited by
// WaitForForgets (daemon_costs.h), which a test that samples the backing
// device after the drop calls next.
absl::Status DropCachesQuiesced(std::string_view backing_dir) {
  RETURN_IF_ERROR(DropCaches(backing_dir));
  ASSIGN_OR_RETURN(FileDescriptor dir, BackingOpenat(DirFd::kCwd, backing_dir,
                                                     O_RDONLY | O_DIRECTORY));
  // A filesystem that cannot freeze (the shell ignores the same) has no
  // deferred work to drain; one that froze must thaw.
  if (BackingIoctl<FIFREEZE>(dir, 0).ok()) {
    RETURN_IF_ERROR(BackingIoctl<FITHAW>(dir, 0).status());
  }
  return DropCaches(backing_dir);
}

void ExpectSameAsBacking(std::string_view backing, std::string_view served) {
  EXPECT_EQ(backing, served)
      << "backing filesystem: '" << backing << "'; dcfs: '" << served << "'";
}

}  // namespace dcfs
