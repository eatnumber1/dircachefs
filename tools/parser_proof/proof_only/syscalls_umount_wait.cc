// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of the helper's side of dcfs/umount_helper.cc for its proof
// (harness_umount_wait.cc): the mount table, fusectl, umount(8), the lock of
// the daemon's file and the texts. Each stub gives any answer that its call may
// give, failures included, and checks what it is asked for.
#include <fcntl.h>
#include <sys/file.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "dcfs/mount_dcfs.h"
#include "tools/parser_proof/added_text.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/umount_wait_ghost.h"

namespace dcfs {

UmountWaitGhost g_umount;

void NoteAdded(std::string_view text) {
  if (g_umount.failed_step == Step::kNothing) return;
  if (g_umount.added_first == 0) g_umount.added_first = text.front();
  g_umount.added_last = text.front();
}

namespace {

// chosen: umount(8)'s process.
constexpr pid_t kChild = 9;

FileDescriptor Opened(int number) {
  g_umount.open[static_cast<size_t>(number)] = true;
  g_umount.found[static_cast<size_t>(number)] = true;
  FileDescriptor fd;
  *reinterpret_cast<int *>(&fd) = number;
  return fd;
}
bool IsOpen(const FileDescriptor &fd, int number) {
  return *reinterpret_cast<const int *>(&fd) == number &&
         g_umount.open[static_cast<size_t>(number)];
}

// `answer`, a failure, is what `step` ends with.
absl::Status FailsWith(Step step, absl::Status answer) {
  Check(g_umount.failed_step == Step::kNothing, "goes-on-after-a-failure");
  g_umount.failed_step = step;
  g_umount.failure = Inlined(answer);
  return answer;
}

// OK or a failure, which is then what `step` ends with.
absl::Status Any(Step step, const void *absl_nonnull name) {
  Check(g_umount.failed_step == Step::kNothing, "goes-on-after-a-failure");
  if (!Either(name)) return absl::OkStatus();
  return FailsWith(step, AnyErrno());
}

// What the unmount ends is asked for before it.
void AskedBefore() { Check(g_umount.runs == 0, "asks-after-the-unmount"); }

// The file that the descriptor held is open on, after the unmount.
absl::StatusOr<struct stat> StatOfHeld(NameGhost &name) {
  if (absl::Status failed = Any(Step::kAskHeld, "stat-held"); !failed.ok()) {
    return failed;
  }
  name.asked = true;
  name.held_device = Any64("held-device");
  name.held_inode = Any64("held-inode");
  struct stat held = {};
  held.st_dev = name.held_device;
  held.st_ino = name.held_inode;
  return held;
}
// The file that its name leads to then, or none.
absl::StatusOr<struct stat> StatOfNamed(NameGhost &name) {
  if (Either("gone")) {
    name.gone = true;
    return ErrnoToStatus(ENOENT, "");
  }
  if (Either("stat-named")) {
    absl::Status failed = AnyErrno();
    Assume(StatusToErrno(failed) != ENOENT);
    return FailsWith(Step::kAskNamed, failed);
  }
  name.device = Any64("device");
  name.inode = Any64("inode");
  struct stat named = {};
  named.st_dev = name.device;
  named.st_ino = name.inode;
  return named;
}

absl::StatusOr<FileDescriptor> OpenTheLockFile(int flags) {
  Check(flags == O_RDONLY, "opened-otherwise");
  g_umount.asked[kLockFile] = true;
  if (Either("no-lock-file")) return ErrnoToStatus(ENOENT, "");
  if (Either("open-lock-file")) {
    absl::Status failed = AnyErrno();
    Assume(StatusToErrno(failed) != ENOENT);
    g_umount.unopened_lock = Inlined(failed);
    return failed;
  }
  return Opened(kLockFile);
}

}  // namespace

// The texts.

std::string DaemonLockPath(std::string_view device, std::string_view dir) {
  Check(device == kDevice && dir == kDaemonLockDir, "another-lock-name");
  return std::string(kLockPath);
}

std::optional<MountEntry> TopmostMountEntry(std::string_view mountinfo,
                                            std::string_view mountpoint) {
  Check(mountinfo == kTable, "another-table");
  bool canonical = mountpoint == kCanonicalTarget;
  Check(canonical || mountpoint == kTarget, "another-mount-asked-for");
  Mounted &mounted = canonical ? g_umount.at_canonical : g_umount.at_target;
  if (!Either("mounted")) {
    mounted = Mounted::kNothing;
    return std::nullopt;
  }
  MountEntry entry;
  entry.device = kDevice;
  // (Of one length whatever it is, as crux copies no text of any length.)
  entry.fstype = "fuse.dcfs";
  mounted = Mounted::kDcfs;
  if (Either("another-type")) {
    entry.fstype.front() = 'b';
    mounted = Mounted::kAnother;
  }
  return entry;
}

absl::Status NativeMountError(int exit_status, std::string_view message) {
  Check(message.empty(), "umounts-failure-said-again");
  g_umount.told_status = exit_status;
  return FailsWith(Step::kUmount, AnyErrno());
}

// The linker resolves these names, as the symbols they override.
// NOLINTBEGIN(misc-use-internal-linkage)

// absl::StrCat of three pieces: a name below a directory.
std::string Joined(
    const absl::AlphaNum &, const absl::AlphaNum &,
    const absl::AlphaNum
        &) __asm__("_ZN4absl12lts_202608176StrCatERKNS0_8AlphaNumES3_S3_");
std::string Joined(const absl::AlphaNum &directory, const absl::AlphaNum &slash,
                   const absl::AlphaNum &name) {
  std::string joined(directory.Piece());
  joined += slash.Piece();
  joined += name.Piece();
  return joined;
}

// A descriptor closes once, whatever close(2) answers.
absl::Status CloseNumbered(int *absl_nonnull fd) __asm__(
    "_ZN7bedrock8syscalls5closeEONS_14FileDescriptorE");
absl::Status CloseNumbered(int *absl_nonnull fd) {
  auto number = static_cast<size_t>(*fd);
  *fd = -1;
  Check(number < kDescriptors && g_umount.open[number], "closed-twice");
  g_umount.open[number] = false;
  if (!Either("close")) return absl::OkStatus();
  ++g_umount.unclosed;
  return AnyErrno();
}

// (Its header's library is only for those that take a lock:
// dcfs/flock_users.txt.)
absl::Status Flock(const FileDescriptor &fd, int operation) __asm__(
    "_ZN4dcfs8syscalls5flockERKN7bedrock14FileDescriptorEi");
absl::Status Flock(const FileDescriptor &fd, int operation) {
  Check(IsOpen(fd, kLockFile), "locks-another");
  if (operation == LOCK_UN) {
    ++g_umount.unlocks;
    if (!Either("unlock")) return absl::OkStatus();
    absl::Status failed = AnyErrno();
    g_umount.unlocked = Inlined(failed);
    return failed;
  }
  Check(operation == LOCK_SH, "locked-otherwise");
  Check(g_umount.ended, "waits-before-the-unmount");
  ++g_umount.waits;
  return Any(Step::kLock, "wait");
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs

namespace bedrock {

std::string ProcFdPath(const FileDescriptor &fd) {
  if (dcfs::IsOpen(fd, dcfs::kFusectl)) return std::string(dcfs::kHeldFusectl);
  dcfs::Check(dcfs::IsOpen(fd, dcfs::kConnection), "another-descriptor");
  return std::string(dcfs::kHeldConnection);
}

absl::StatusOr<std::string> ReadMountinfo() {
  dcfs::AskedBefore();
  dcfs::g_umount.table_asked = true;
  if (dcfs::Either("table")) return dcfs::AnyErrno();
  dcfs::g_umount.table_read = true;
  return std::string(dcfs::kTable);
}

std::vector<std::string> CallersEnvironment() {
  std::vector<std::string> environment;
  environment.emplace_back(dcfs::kEnvironment);
  return environment;
}

namespace syscalls {

absl::StatusOr<std::string> realpath(std::string_view path) {
  dcfs::AskedBefore();
  // Where something is mounted a server may have to answer, and may not.
  dcfs::Check(path == dcfs::kTarget &&
                  dcfs::g_umount.at_target == dcfs::Mounted::kNothing,
              "asks-a-mounted-path");
  dcfs::g_umount.resolve_asked = true;
  if (dcfs::Either("resolve")) return dcfs::AnyErrno();
  dcfs::g_umount.resolved = true;
  return std::string(dcfs::kCanonicalTarget);
}

absl::StatusOr<FileDescriptor> open(std::string_view path, int flags, mode_t) {
  dcfs::AskedBefore();
  if (path == dcfs::kLockPath) return dcfs::OpenTheLockFile(flags);
  dcfs::Check(flags == (O_PATH | O_DIRECTORY), "opened-otherwise");
  bool root = path == dcfs::kFusectlPath;
  // The connection of the very fusectl that is held.
  dcfs::Check(root || path == dcfs::kHeldFusectlsConnection, "opens-another");
  int number = root ? dcfs::kFusectl : dcfs::kConnection;
  dcfs::g_umount.asked[static_cast<size_t>(number)] = true;
  if (dcfs::Either("open")) return dcfs::AnyErrno();
  return dcfs::Opened(number);
}

absl::StatusOr<struct stat> stat(std::string_view path) {
  dcfs::UmountWaitGhost &ghost = dcfs::g_umount;
  dcfs::Check(ghost.ended, "asks-before-the-unmount");
  if (path == dcfs::kHeldConnection) return dcfs::StatOfHeld(ghost.connection);
  if (path == dcfs::kConnectionPath) return dcfs::StatOfNamed(ghost.connection);
  if (path == dcfs::kHeldFusectl) return dcfs::StatOfHeld(ghost.fusectl);
  dcfs::Check(path == dcfs::kFusectlPath, "asks-for-another");
  return dcfs::StatOfNamed(ghost.fusectl);
}

absl::StatusOr<pid_t> posix_spawn(std::string_view path,
                                  std::span<const SpawnAction> actions,
                                  std::span<const std::string> argv,
                                  std::span<const std::string> envp) {
  dcfs::Check(path == "/bin/umount" && actions.empty(), "runs-another");
  // Beside the options: its name, "-i" and the target.
  constexpr size_t kOthers = 3;
  dcfs::Check(argv.size() == dcfs::kForwarded.size() + kOthers &&
                  argv[0] == "umount" && argv[1] == "-i" &&
                  argv[2] == dcfs::kForwarded[0] &&
                  argv[argv.size() - 2] == dcfs::kForwarded[1] &&
                  argv.back() == dcfs::kTarget,
              "run-otherwise");
  dcfs::Check(envp.size() == 1 && envp[0] == dcfs::kEnvironment,
              "another-environment");
  ++dcfs::g_umount.runs;
  if (absl::Status failed = dcfs::Any(dcfs::Step::kSpawn, "spawn");
      !failed.ok()) {
    return failed;
  }
  return dcfs::kChild;
}

absl::StatusOr<pid_t> waitpid(pid_t pid, int *absl_nullable status,
                              int options) {
  dcfs::Check(pid == dcfs::kChild && options == 0 && status != nullptr &&
                  dcfs::g_umount.runs == 1 && !dcfs::g_umount.ended,
              "waits-for-another");
  if (absl::Status failed = dcfs::Any(dcfs::Step::kWaitForUmount, "waitpid");
      !failed.ok()) {
    return failed;
  }
  dcfs::g_umount.ended = true;
  dcfs::g_umount.wait_status = static_cast<int>(dcfs::Any32("wait-status"));
  *status = dcfs::g_umount.wait_status;
  return pid;
}

}  // namespace syscalls
}  // namespace bedrock
