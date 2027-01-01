// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Mounting dcfs behind an autofs direct mount (x-systemd.automount, F3239).
// No proof, and none tried: crux-llvm and TLA+ cannot model Linux fs/autofs
// (autofs_d_manage, autofs_oz_mode, autofs_mount_wait) across mount.dcfs's
// fork, setsid, realpath and private-namespace mount; the hang lives in the
// real kernel. Plays autofs's daemon in oz_pgrp, triggers from another
// session, leaves the wait queue pending, and runs mount.dcfs in oz_pgrp. No
// sleep or timer: poll waits on pidfd, autofs pipe, and perf switches.

#include <fcntl.h>
#include <linux/auto_fs.h>
// include-cleaner looks for SIGKILL in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <signal.h>
#include <sys/mman.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/poll.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/context_switches.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/mount_dcfs.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace bedrock {

template <>
struct IoctlRequest<AUTOFS_IOC_READY> {
  static constexpr std::string_view kName = "AUTOFS_IOC_READY";
  using Argument = autofs_wqt_t;
};

template <>
struct IoctlRequest<AUTOFS_IOC_FAIL> {
  static constexpr std::string_view kName = "AUTOFS_IOC_FAIL";
  using Argument = autofs_wqt_t;
};

template <>
struct IoctlRequest<AUTOFS_IOC_CATATONIC> {
  static constexpr std::string_view kName = "AUTOFS_IOC_CATATONIC";
  using Argument = void;
};

}  // namespace bedrock

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

constexpr std::string_view kFusectl = "/sys/fs/fuse/connections";
constexpr std::string_view kAutofsWchan = "autofs_wait";
constexpr int kSetupFailed = 126;
constexpr int kExecFailed = 127;
constexpr int kTriggerSetsidFailed = 10;
constexpr int kTriggerReadFailed = 11;
constexpr int kTriggerWriteFailed = 12;
constexpr mode_t kFifoMode = 0600;
constexpr mode_t kLogMode = 0600;
constexpr size_t kPerfBufferPages = 2;
constexpr size_t kStatAfterNameOffset = 2;
constexpr size_t kPpidFieldIndex = 1;
constexpr size_t kPollFds = 4;
constexpr size_t kWrapperPollIndex = 0;
constexpr size_t kAutofsPollIndex = 1;
constexpr size_t kWrapperSwitchPollIndex = 2;
constexpr size_t kMountinfoPollIndex = 2;
constexpr size_t kDaemonSwitchPollIndex = 3;

// A pollable context-switch event on one task: perf_poll clears the pending
// wakeup on each poll, so polling this alongside a pidfd and pipe wakes on
// every switch without busy-spinning or timing out.
class SwitchWatch {
 public:
  static absl::StatusOr<SwitchWatch> Open(pid_t tid) {
    ASSIGN_OR_RETURN(FileDescriptor event, PerfEventOpenContextSwitches(tid));
    size_t size = kPerfBufferPages * syscalls::page_size();
    ASSIGN_OR_RETURN(
        void *absl_nonnull buffer,
        syscalls::mmap(nullptr, size, PROT_READ, MAP_SHARED, event, 0));
    return SwitchWatch(std::move(event), buffer, size);
  }
  SwitchWatch() = default;
  SwitchWatch(SwitchWatch &&other) noexcept
      : event_(std::move(other.event_)),
        buffer_(std::exchange(other.buffer_, nullptr)),
        size_(other.size_) {}
  SwitchWatch &operator=(SwitchWatch &&other) noexcept {
    if (this == &other) return *this;
    Reset();
    event_ = std::move(other.event_);
    buffer_ = std::exchange(other.buffer_, nullptr);
    size_ = other.size_;
    return *this;
  }
  SwitchWatch(const SwitchWatch &) = delete;
  SwitchWatch &operator=(const SwitchWatch &) = delete;
  ~SwitchWatch() { Reset(); }

  const FileDescriptor &fd() const { return event_; }
  bool valid() const { return event_.valid(); }

 private:
  SwitchWatch(FileDescriptor event, void *absl_nonnull buffer, size_t size)
      : event_(std::move(event)), buffer_(buffer), size_(size) {}

  void Reset() {
    if (buffer_ != nullptr) {
      LogIfFailed(syscalls::munmap(buffer_, size_), "unmapping perf buffer");
      buffer_ = nullptr;
    }
    event_ = FileDescriptor();
  }

  FileDescriptor event_;
  void *absl_nullable buffer_ = nullptr;
  size_t size_ = 0;
};

absl::Status MountFusectlIfNeeded() {
  ASSIGN_OR_RETURN(std::string mountinfo, ReadMountinfo());
  if (absl::StrContains(mountinfo, absl::StrCat(" ", kFusectl, " "))) {
    return absl::OkStatus();
  }
  return BackingMount("fusectl", kFusectl, "fusectl", 0, nullptr);
}

// Trimmed text of /proc/<pid>/<name>, or nullopt if the task went away.
absl::StatusOr<std::optional<std::string>> ReadProcField(
    pid_t pid, std::string_view name) {
  absl::StatusOr<std::string> text =
      ReadFileToString(absl::StrCat("/proc/", pid, "/", name));
  if (!text.ok()) {
    if (StatusToErrno(text.status()) == ENOENT) return std::nullopt;
    return text.status();
  }
  return std::string(absl::StripAsciiWhitespace(*text));
}

// The direct child of `parent` in /proc, if one exists.
absl::StatusOr<std::optional<pid_t>> FindChildOf(pid_t parent) {
  ASSIGN_OR_RETURN(std::vector<std::string> entries, ListDirectory("/proc"));
  for (const std::string &name : entries) {
    pid_t pid = 0;
    if (!absl::SimpleAtoi(name, &pid) || pid <= 0) continue;
    ASSIGN_OR_RETURN(std::optional<std::string> stat,
                     ReadProcField(pid, "stat"));
    if (!stat.has_value()) continue;
    size_t close = stat->rfind(')');
    if (close == std::string::npos ||
        close + kStatAfterNameOffset >= stat->size()) {
      continue;
    }
    std::vector<std::string_view> fields = absl::StrSplit(
        std::string_view(*stat).substr(close + kStatAfterNameOffset), ' ');
    pid_t ppid = 0;
    if (fields.size() > kPpidFieldIndex &&
        absl::SimpleAtoi(fields[kPpidFieldIndex], &ppid) && ppid == parent) {
      return pid;
    }
  }
  return std::nullopt;
}

// A direct autofs mount whose oz_pgrp is this process's own process group.
struct AutofsDirect {
  std::string mountpoint;
  FileDescriptor pipe_read;
  FileDescriptor root;

  absl::Status Ready(autofs_wqt_t token) const {
    return BackingIoctl<AUTOFS_IOC_READY>(root, token).status();
  }
  absl::Status Fail(autofs_wqt_t token) const {
    return BackingIoctl<AUTOFS_IOC_FAIL>(root, token).status();
  }
  void TearDown() {
    if (root.valid()) {
      LogIfFailed(BackingIoctl<AUTOFS_IOC_CATATONIC>(root).status(),
                  "putting autofs in catatonic mode");
      LogIfFailed(root.Close(), "closing autofs root");
    }
    if (pipe_read.valid()) {
      LogIfFailed(pipe_read.Close(), "closing autofs pipe");
    }
    if (!mountpoint.empty()) {
      LogIfFailed(BackingUmount2(mountpoint, MNT_DETACH),
                  "unmounting autofs mount point");
    }
  }
};

// Mounts a direct autofs on `mountpoint` using a FIFO as the kernel packet
// pipe. The caller stays in oz_pgrp, so opening `mountpoint` afterwards does
// not trigger an automount.
absl::StatusOr<AutofsDirect> MountAutofsDirect(std::string_view mountpoint,
                                               std::string_view fifo_path) {
  RETURN_IF_ERROR(
      BackingMknodat(DirFd::kCwd, fifo_path, S_IFIFO | kFifoMode, 0));
  absl::Cleanup remove_fifo = [&] {
    LogIfFailed(BackingUnlinkat(DirFd::kCwd, fifo_path, 0),
                "removing autofs FIFO");
  };
  ASSIGN_OR_RETURN(
      FileDescriptor pipe_read,
      BackingOpenat(DirFd::kCwd, fifo_path, O_RDONLY | O_NONBLOCK));
  ASSIGN_OR_RETURN(FileDescriptor pipe_write,
                   BackingOpenat(DirFd::kCwd, fifo_path, O_WRONLY));
  std::string fd_path = ProcFdPath(pipe_write);
  std::string fd_number = fd_path.substr(fd_path.rfind('/') + 1);
  std::string data =
      absl::StrCat("fd=", fd_number, ",minproto=5,maxproto=5,direct");
  RETURN_IF_ERROR(
      BackingMount("autofs", mountpoint, "autofs", 0, data.c_str()));
  // The kernel took its own reference on pipe_write; drop ours.
  RETURN_IF_ERROR(pipe_write.Close());
  ASSIGN_OR_RETURN(FileDescriptor root, BackingOpenat(DirFd::kCwd, mountpoint,
                                                      O_RDONLY | O_DIRECTORY));
  return AutofsDirect{.mountpoint = std::string(mountpoint),
                      .pipe_read = std::move(pipe_read),
                      .root = std::move(root)};
}

// Reads one v5 autofs packet from `pipe_read`, waiting with no timeout.
absl::StatusOr<autofs_v5_packet> ReadAutofsPacket(
    const FileDescriptor &pipe_read) {
  std::array<syscalls::PollEntry, 1> wait = {
      syscalls::PollEntry{.fd = pipe_read, .events = POLLIN}};
  RETURN_IF_ERROR(syscalls::poll(wait, absl::InfiniteDuration()).status());
  autofs_v5_packet pkt = {};
  ASSIGN_OR_RETURN(size_t n, BackingRead(pipe_read, &pkt, sizeof(pkt)));
  if (n != sizeof(pkt)) {
    return InternalErrorBuilder() << "short autofs packet: got " << n
                                  << " bytes, expected " << sizeof(pkt);
  }
  return pkt;
}

// Unmounts dcfs at `mountpoint` using umount.fuse.dcfs so the daemon exits
// cleanly before tearing down the underlying autofs mount.
absl::Status UmountDcfs(std::string_view mountpoint) {
  ASSIGN_OR_RETURN(pid_t child, syscalls::fork());
  if (child == 0) {
    std::vector<std::string> argv = {"umount.fuse.dcfs",
                                     std::string(mountpoint)};
    syscalls::_exit(syscalls::execv(kDcfsBinary, argv).ok() ? 0 : kExecFailed);
  }
  int status = -1;
  RETURN_IF_ERROR(syscalls::waitpid(child, &status, 0).status());
  if (status != 0) {
    return InternalErrorBuilder() << "umount.fuse.dcfs " << mountpoint << ": "
                                  << DescribeWaitStatus(status);
  }
  return absl::OkStatus();
}

// Spawns a child outside oz_pgrp (via setsid) that reads `path` and writes its
// contents to `result_path`, triggering the direct autofs mount.
struct TriggerChild {
  pid_t pid = 0;
  std::string result_path;
};
absl::StatusOr<TriggerChild> SpawnTrigger(std::string_view path,
                                          std::string_view result_path) {
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    if (!syscalls::setsid().ok()) syscalls::_exit(kTriggerSetsidFailed);
    absl::StatusOr<std::string> content = ReadFileToString(path);
    if (!content.ok()) {
      LogIfFailed(WriteFile(result_path,
                            absl::StrCat("ERR:", content.status().ToString())),
                  "recording trigger read error");
      syscalls::_exit(kTriggerReadFailed);
    }
    if (!WriteFile(result_path, *content).ok()) {
      syscalls::_exit(kTriggerWriteFailed);
    }
    syscalls::_exit(0);
  }
  return TriggerChild{.pid = pid, .result_path = std::string(result_path)};
}

// Forks and runs mount.dcfs in the caller's process group (oz_pgrp), capturing
// stdout and stderr in `log_path`.
absl::StatusOr<pid_t> SpawnMountWrapper(std::string_view source,
                                        std::string_view mountpoint,
                                        std::string_view cache_db,
                                        std::string_view log_path,
                                        bool foreground) {
  ASSIGN_OR_RETURN(FileDescriptor log_fd,
                   BackingOpenat(DirFd::kCwd, log_path,
                                 O_WRONLY | O_CREAT | O_TRUNC, kLogMode));
  ASSIGN_OR_RETURN(pid_t wrapper, syscalls::fork());
  if (wrapper == 0) {
    if (!syscalls::dup2(log_fd, STDOUT_FILENO).ok() ||
        !syscalls::dup2(log_fd, STDERR_FILENO).ok()) {
      syscalls::_exit(kSetupFailed);
    }
    std::string opts =
        absl::StrCat("cache_db=", cache_db, foreground ? ",foreground" : "");
    std::vector<std::string> argv = {"mount.dcfs", "-o", std::move(opts),
                                     std::string(source),
                                     std::string(mountpoint)};
    syscalls::_exit(syscalls::execv(kDcfsBinary, argv).ok() ? 0 : kExecFailed);
  }
  RETURN_IF_ERROR(log_fd.Close());
  return wrapper;
}

void KillAndReapWrapper(pid_t wrapper, std::optional<pid_t> daemon_pid) {
  if (daemon_pid.has_value()) {
    LogIfFailed(syscalls::kill(*daemon_pid, SIGKILL),
                "killing hung dcfs daemon");
  }
  LogIfFailed(syscalls::kill(wrapper, SIGKILL), "killing mount.dcfs wrapper");
  int ignored = 0;
  LogIfFailed(syscalls::waitpid(wrapper, &ignored, 0).status(),
              "reaping killed mount.dcfs wrapper");
}

// Fails immediately if `checked` is sleeping in `kAutofsWchan`.
absl::Status CheckPidNotHung(pid_t checked, pid_t wrapper,
                             std::optional<pid_t> daemon_pid) {
  ASSIGN_OR_RETURN(std::optional<std::string> wchan,
                   ReadProcField(checked, "wchan"));
  if (!wchan.has_value() || *wchan != kAutofsWchan) return absl::OkStatus();
  ASSIGN_OR_RETURN(std::optional<std::string> syscall,
                   ReadProcField(checked, "syscall"));
  KillAndReapWrapper(wrapper, daemon_pid);
  std::string trace =
      syscall.has_value() ? absl::StrCat(" syscall=[", *syscall, "]") : "";
  return FailedPreconditionErrorBuilder()
         << "mount.dcfs daemon (pid " << checked << ") hung in wchan=" << *wchan
         << trace;
}

// Attaches a context-switch watch to `wrapper`'s daemon child once forked, and
// fails immediately if the daemon is sleeping in `kAutofsWchan`.
absl::Status CheckDaemonNotHung(pid_t wrapper, std::optional<pid_t> &daemon_pid,
                                SwitchWatch &daemon_switches) {
  if (!daemon_pid.has_value()) {
    ASSIGN_OR_RETURN(std::optional<pid_t> child, FindChildOf(wrapper));
    if (!child.has_value()) return absl::OkStatus();
    daemon_pid = *child;
    absl::StatusOr<SwitchWatch> watch = SwitchWatch::Open(*daemon_pid);
    if (!watch.ok() && StatusToErrno(watch.status()) != ESRCH) {
      return watch.status();
    }
    if (watch.ok()) daemon_switches = *std::move(watch);
  }
  return CheckPidNotHung(*daemon_pid, wrapper, daemon_pid);
}

absl::Status UnexpectedAutofsPacket(const AutofsDirect &autofs, pid_t wrapper,
                                    std::optional<pid_t> daemon_pid) {
  autofs_v5_packet pkt = {};
  LogIfFailed(BackingRead(autofs.pipe_read, &pkt, sizeof(pkt)).status(),
              "reading unexpected autofs packet");
  KillAndReapWrapper(wrapper, daemon_pid);
  return FailedPreconditionErrorBuilder()
         << "unexpected autofs packet while mount.dcfs ran: type="
         << pkt.hdr.type << " pid=" << pkt.pid
         << " token=" << pkt.wait_queue_token;
}

absl::Status WaitWrapperExit(pid_t wrapper, std::string_view log_path) {
  int wait_status = -1;
  RETURN_IF_ERROR(syscalls::waitpid(wrapper, &wait_status, 0).status());
  if (wait_status == 0) return absl::OkStatus();
  absl::StatusOr<std::string> log = ReadFileToString(log_path);
  LogIfFailed(log.status(), "reading mount.dcfs log");
  return InternalErrorBuilder()
         << "mount.dcfs failed (" << DescribeWaitStatus(wait_status)
         << "): " << log.value_or("<unreadable>");
}

// Runs mount.dcfs in oz_pgrp while a trigger token is pending on `autofs`.
// Returns OK when mount.dcfs exits 0 without triggering an unexpected autofs
// packet or blocking in `kAutofsWchan`.
absl::Status RunMountDcfsBehindAutofs(const AutofsDirect &autofs,
                                      std::string_view source,
                                      std::string_view mountpoint,
                                      std::string_view cache_db) {
  std::string log_path = absl::StrCat(TestTmp(), "/mount_dcfs.log");
  ASSIGN_OR_RETURN(pid_t wrapper,
                   SpawnMountWrapper(source, mountpoint, cache_db, log_path,
                                     /*foreground=*/false));
  ASSIGN_OR_RETURN(FileDescriptor wrapper_done, syscalls::pidfd_open(wrapper));
  ASSIGN_OR_RETURN(SwitchWatch wrapper_switches, SwitchWatch::Open(wrapper));
  std::optional<pid_t> daemon_pid;
  SwitchWatch daemon_switches;

  while (true) {
    RETURN_IF_ERROR(CheckDaemonNotHung(wrapper, daemon_pid, daemon_switches));
    std::array<syscalls::PollEntry, kPollFds> fds = {
        syscalls::PollEntry{.fd = wrapper_done, .events = POLLIN},
        syscalls::PollEntry{.fd = autofs.pipe_read, .events = POLLIN},
        wrapper_switches.valid()
            ? syscalls::PollEntry{.fd = wrapper_switches.fd(), .events = POLLIN}
            : syscalls::PollEntry{},
        daemon_switches.valid()
            ? syscalls::PollEntry{.fd = daemon_switches.fd(), .events = POLLIN}
            : syscalls::PollEntry{},
    };
    RETURN_IF_ERROR(syscalls::poll(fds, absl::InfiniteDuration()).status());
    if ((fds[kAutofsPollIndex].revents & POLLIN) != 0) {
      return UnexpectedAutofsPacket(autofs, wrapper, daemon_pid);
    }
    if ((fds[kWrapperPollIndex].revents & POLLIN) != 0) break;
    if ((fds[kWrapperSwitchPollIndex].revents & POLLHUP) != 0) {
      wrapper_switches = SwitchWatch();
    }
    if ((fds[kDaemonSwitchPollIndex].revents & POLLHUP) != 0) {
      daemon_switches = SwitchWatch();
    }
  }
  return WaitWrapperExit(wrapper, log_path);
}

absl::Status ForegroundExitedEarly(pid_t fg, std::string_view log_path) {
  absl::Status waited = WaitWrapperExit(fg, log_path);
  if (!waited.ok()) return waited;
  return InternalErrorBuilder()
         << "foreground mount.dcfs exited 0 before mounting";
}

// Starts a foreground mount.dcfs in oz_pgrp while a trigger token is pending on
// `autofs`, waiting with no timer on pidfd, autofs pipe, mountinfo, and perf
// context switches until fuse.dcfs is topmost at `mountpoint`.
absl::StatusOr<pid_t> StartForegroundBehindAutofs(const AutofsDirect &autofs,
                                                  std::string_view source,
                                                  std::string_view mountpoint,
                                                  std::string_view cache_db) {
  std::string log_path = absl::StrCat(TestTmp(), "/mount_dcfs_fg.log");
  ASSIGN_OR_RETURN(pid_t fg,
                   SpawnMountWrapper(source, mountpoint, cache_db, log_path,
                                     /*foreground=*/true));
  ASSIGN_OR_RETURN(FileDescriptor fg_done, syscalls::pidfd_open(fg));
  ASSIGN_OR_RETURN(SwitchWatch fg_switches, SwitchWatch::Open(fg));
  ASSIGN_OR_RETURN(
      FileDescriptor mountinfo_fd,
      BackingOpenat(DirFd::kCwd, "/proc/self/mountinfo", O_RDONLY));

  while (true) {
    RETURN_IF_ERROR(CheckPidNotHung(fg, fg, std::nullopt));
    ASSIGN_OR_RETURN(std::string mountinfo, ReadMountinfo());
    if (MountDeviceOfFuseDcfs(mountinfo, mountpoint).has_value()) return fg;
    std::array<syscalls::PollEntry, kPollFds> fds = {
        syscalls::PollEntry{.fd = fg_done, .events = POLLIN},
        syscalls::PollEntry{.fd = autofs.pipe_read, .events = POLLIN},
        syscalls::PollEntry{.fd = mountinfo_fd, .events = POLLPRI},
        fg_switches.valid()
            ? syscalls::PollEntry{.fd = fg_switches.fd(), .events = POLLIN}
            : syscalls::PollEntry{},
    };
    RETURN_IF_ERROR(syscalls::poll(fds, absl::InfiniteDuration()).status());
    if ((fds[kAutofsPollIndex].revents & POLLIN) != 0) {
      return UnexpectedAutofsPacket(autofs, fg, std::nullopt);
    }
    if ((fds[kWrapperPollIndex].revents & POLLIN) != 0) {
      return ForegroundExitedEarly(fg, log_path);
    }
    if ((fds[kMountinfoPollIndex].revents & (POLLERR | POLLPRI)) != 0) {
      ASSIGN_OR_RETURN(
          mountinfo_fd,
          BackingOpenat(DirFd::kCwd, "/proc/self/mountinfo", O_RDONLY));
    }
    if ((fds[kDaemonSwitchPollIndex].revents & POLLHUP) != 0) {
      fg_switches = SwitchWatch();
    }
  }
}

// Reaps `trigger`, failing its pending autofs token first if unanswered.
void CleanUpTrigger(const AutofsDirect &autofs, autofs_wqt_t pending_token,
                    bool answered, pid_t trigger_pid) {
  if (!answered && pending_token != 0) {
    LogIfFailed(autofs.Fail(pending_token), "failing pending autofs token");
  }
  if (trigger_pid > 0) {
    int ignored = 0;
    LogIfFailed(syscalls::waitpid(trigger_pid, &ignored, 0).status(),
                "reaping trigger child");
  }
}

TEST(AutofsMountTest, DirectAutomountBehindSystemdDoesNotHang) {
  ASSERT_THAT(MountFusectlIfNeeded(), IsOk());
  struct Case {
    std::string_view name;
    bool through_symlink;
  };
  for (const Case &c : {Case{.name = "direct", .through_symlink = false},
                        Case{.name = "symlink", .through_symlink = true}}) {
    SCOPED_TRACE(c.name);
    std::string src = absl::StrCat(TestTmp(), "/", c.name, "_src");
    std::string mnt = absl::StrCat(TestTmp(), "/", c.name, "_mnt");
    std::string mount_arg = mnt;
    ASSERT_THAT(Mkdir(src), IsOk());
    ASSERT_THAT(Mkdir(mnt), IsOk());
    if (c.through_symlink) {
      mount_arg = absl::StrCat(TestTmp(), "/", c.name, "_link");
      ASSERT_THAT(syscalls::symlink(mnt, mount_arg), IsOk());
    }
    std::string payload = absl::StrCat("hello-", c.name);
    ASSERT_THAT(WriteFile(absl::StrCat(src, "/hello"), payload), IsOk());

    std::string fifo = absl::StrCat(TestTmp(), "/", c.name, "_autofs.fifo");
    ASSERT_OK_AND_ASSIGN(AutofsDirect autofs, MountAutofsDirect(mnt, fifo));
    absl::Cleanup tear_down_autofs = [&] { autofs.TearDown(); };

    std::string result_path =
        absl::StrCat(TestTmp(), "/", c.name, "_trigger.out");
    ASSERT_OK_AND_ASSIGN(
        TriggerChild trigger,
        SpawnTrigger(absl::StrCat(mnt, "/hello"), result_path));
    autofs_wqt_t pending_token = 0;
    bool answered = false;
    absl::Cleanup clean_trigger = [&] {
      CleanUpTrigger(autofs, pending_token, answered, trigger.pid);
    };

    ASSERT_OK_AND_ASSIGN(autofs_v5_packet pkt,
                         ReadAutofsPacket(autofs.pipe_read));
    ASSERT_EQ(pkt.hdr.type, autofs_ptype_missing_direct);
    ASSERT_EQ(static_cast<pid_t>(pkt.pid), trigger.pid);
    pending_token = pkt.wait_queue_token;

    ASSERT_THAT(
        RunMountDcfsBehindAutofs(autofs, src, mount_arg,
                                 absl::StrCat("/cache/autofs_", c.name, ".db")),
        IsOk());

    absl::Cleanup unmount_dcfs = [&] {
      LogIfFailed(UmountDcfs(mnt), "unmounting dcfs during cleanup");
    };
    ASSERT_OK_AND_ASSIGN(std::string mountinfo, ReadMountinfo());
    EXPECT_NE(MountDeviceOfFuseDcfs(mountinfo, mnt), std::nullopt);
    ASSERT_THAT(autofs.Ready(pending_token), IsOk());
    answered = true;

    int trigger_status = -1;
    ASSERT_THAT(syscalls::waitpid(trigger.pid, &trigger_status, 0), IsOk());
    trigger.pid = 0;
    EXPECT_EQ(trigger_status, 0);
    EXPECT_THAT(ReadFileToString(result_path), IsOkAndHolds(payload));

    std::move(unmount_dcfs).Cancel();
    EXPECT_THAT(UmountDcfs(mnt), IsOk());
  }
}

// A foreground dcfs (no wrapper, stays in oz_pgrp) still mounts and serves
// behind a pending direct autofs mount.
TEST(AutofsMountTest, DirectAutomountForeground) {
  ASSERT_THAT(MountFusectlIfNeeded(), IsOk());
  std::string src = absl::StrCat(TestTmp(), "/fg_src");
  std::string mnt = absl::StrCat(TestTmp(), "/fg_mnt");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(src, "/hello"), "foreground"), IsOk());

  ASSERT_OK_AND_ASSIGN(
      AutofsDirect autofs,
      MountAutofsDirect(mnt, absl::StrCat(TestTmp(), "/autofs_fg.fifo")));
  absl::Cleanup tear_down_autofs = [&] { autofs.TearDown(); };

  std::string result_path = absl::StrCat(TestTmp(), "/trigger_fg.out");
  ASSERT_OK_AND_ASSIGN(TriggerChild trigger,
                       SpawnTrigger(absl::StrCat(mnt, "/hello"), result_path));
  autofs_wqt_t pending_token = 0;
  bool answered = false;
  absl::Cleanup clean_trigger = [&] {
    CleanUpTrigger(autofs, pending_token, answered, trigger.pid);
  };

  ASSERT_OK_AND_ASSIGN(autofs_v5_packet pkt,
                       ReadAutofsPacket(autofs.pipe_read));
  ASSERT_EQ(pkt.hdr.type, autofs_ptype_missing_direct);
  ASSERT_EQ(static_cast<pid_t>(pkt.pid), trigger.pid);
  pending_token = pkt.wait_queue_token;

  ASSERT_OK_AND_ASSIGN(
      pid_t fg_pid,
      StartForegroundBehindAutofs(autofs, src, mnt, "/cache/autofs_fg.db"));
  absl::Cleanup clean_fg = [&] {
    LogIfFailed(UmountDcfs(mnt), "unmounting foreground dcfs during cleanup");
    KillAndReapWrapper(fg_pid, std::nullopt);
  };
  ASSERT_THAT(autofs.Ready(pending_token), IsOk());
  answered = true;

  int trigger_status = -1;
  ASSERT_THAT(syscalls::waitpid(trigger.pid, &trigger_status, 0), IsOk());
  trigger.pid = 0;
  EXPECT_EQ(trigger_status, 0);
  EXPECT_THAT(ReadFileToString(result_path), IsOkAndHolds("foreground"));

  std::move(clean_fg).Cancel();
  EXPECT_THAT(UmountDcfs(mnt), IsOk());
  int fg_status = -1;
  ASSERT_THAT(syscalls::waitpid(fg_pid, &fg_status, 0), IsOk());
  EXPECT_EQ(fg_status, 0);
}

// Where what mount.dcfs walks to besides MOUNTPOINT lies at or below the mount
// point that waits for it, nothing is there yet: the mount fails, and does not
// wait for itself (row F3292).
TEST(AutofsMountTest, AMountOfWhatIsBelowTheAutomountFailsAndDoesNotHang) {
  ASSERT_THAT(MountFusectlIfNeeded(), IsOk());
  struct Case {
    std::string_view name;
    // Below the directory of the case, where "mnt" is the automount.
    std::string_view source;
    std::string_view cache_db;
  };
  for (const Case &c :
       {Case{.name = "source_at", .source = "mnt", .cache_db = "cache.db"},
        Case{.name = "source_below",
             .source = "mnt/src",
             .cache_db = "cache.db"},
        Case{.name = "cache_below",
             .source = "src",
             .cache_db = "mnt/cache.db"}}) {
    SCOPED_TRACE(c.name);
    std::string dir = absl::StrCat(TestTmp(), "/", c.name);
    std::string mnt = absl::StrCat(dir, "/mnt");
    ASSERT_THAT(Mkdir(dir), IsOk());
    ASSERT_THAT(Mkdir(absl::StrCat(dir, "/src")), IsOk());
    ASSERT_THAT(Mkdir(mnt), IsOk());
    ASSERT_OK_AND_ASSIGN(AutofsDirect autofs,
                         MountAutofsDirect(mnt, absl::StrCat(dir, "/fifo")));
    absl::Cleanup tear_down_autofs = [&] { autofs.TearDown(); };
    ASSERT_OK_AND_ASSIGN(TriggerChild trigger,
                         SpawnTrigger(absl::StrCat(mnt, "/hello"),
                                      absl::StrCat(dir, "/trigger.out")));
    autofs_wqt_t pending_token = 0;
    absl::Cleanup clean_trigger = [&] {
      CleanUpTrigger(autofs, pending_token, /*answered=*/false, trigger.pid);
    };
    ASSERT_OK_AND_ASSIGN(autofs_v5_packet pkt,
                         ReadAutofsPacket(autofs.pipe_read));
    pending_token = pkt.wait_queue_token;

    ASSERT_THAT(
        RunMountDcfsBehindAutofs(autofs, absl::StrCat(dir, "/", c.source), mnt,
                                 absl::StrCat(dir, "/", c.cache_db)),
        StatusIs(absl::StatusCode::kInternal,
                 HasSubstr("mount.dcfs failed (exited with status 32")));
    ASSERT_OK_AND_ASSIGN(std::string mountinfo, ReadMountinfo());
    EXPECT_EQ(MountDeviceOfFuseDcfs(mountinfo, mnt), std::nullopt);
  }
}

}  // namespace
}  // namespace dcfs
