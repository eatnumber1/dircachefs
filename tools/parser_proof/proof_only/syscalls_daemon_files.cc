// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of the daemon's side of dcfs/umount_helper.cc for its proofs
// (harness_daemon_files.cc): the lock directory, the locks of the files in it,
// the mount table and the texts. Each stub gives any answer that its call may
// give, failures included, and checks what it is asked for.
#include <fcntl.h>
#include <sys/file.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "dcfs/mount_dcfs.h"
#include "tools/parser_proof/added_text.h"
#include "tools/parser_proof/daemon_files_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

DaemonFilesGhost g_files;
MountedGhost g_mounted;

FileDescriptor Numbered(int number) {
  FileDescriptor fd;
  *reinterpret_cast<int *>(&fd) = number;
  return fd;
}
int NumberOf(const FileDescriptor &fd) {
  return *reinterpret_cast<const int *>(&fd);
}

void NoteAdded(std::string_view text) {
  if (g_files.failed_step == Step::kNothing) return;
  if (g_files.added_first == 0) g_files.added_first = text.front();
  g_files.added_last = text.front();
}

namespace {

bool IsOpen(const FileDescriptor &fd, int number) {
  return NumberOf(fd) == number &&
         g_files.closed_at[static_cast<size_t>(number)] == 0;
}

// `answer`, a failure, is what `step` ends with.
absl::Status FailsWith(Step step, absl::Status answer) {
  Check(g_files.failed_step == Step::kNothing, "goes-on-after-a-failure");
  g_files.failed_step = step;
  g_files.failure = Inlined(answer);
  return answer;
}

// OK or a failure, which is then what `step` ends with.
absl::Status Any(Step step, const void *absl_nonnull name) {
  Check(g_files.failed_step == Step::kNothing, "goes-on-after-a-failure");
  if (!Either(name)) return absl::OkStatus();
  return FailsWith(step, AnyErrno());
}

// A failure whose errno is not `other`.
absl::Status AnyErrnoBut(int other) {
  absl::Status failed = AnyErrno();
  Assume(StatusToErrno(failed) != other);
  return failed;
}

bool InLockDirectory(DirFd dir) {
  return dir.descriptor() != nullptr &&
         IsOpen(*dir.descriptor(), kLockDirectory);
}

absl::StatusOr<FileDescriptor> OpenTheDirectory(int flags) {
  Check(g_files.directory, "opened-though-not-there");
  Check(flags == (O_PATH | O_DIRECTORY), "opened-otherwise");
  if (absl::Status failed = Any(Step::kOpenDirectory, "open-directory");
      !failed.ok()) {
    return failed;
  }
  return Numbered(kLockDirectory);
}

absl::StatusOr<FileDescriptor> OpenTheTable(std::string_view path, int flags) {
  Check(path == "self/mountinfo" && flags == O_RDONLY, "another-table");
  if (absl::Status failed = Any(Step::kOpenTable, "open-table"); !failed.ok()) {
    return failed;
  }
  return Numbered(kMountTable);
}

absl::StatusOr<FileDescriptor> MakeTheFile(int flags, mode_t mode) {
  // chosen: what the file is for its owner alone, root.
  constexpr mode_t kOwnersAlone = 0600;
  Check(flags == (O_RDWR | O_CREAT | O_EXCL) && mode == kOwnersAlone,
        "made-otherwise");
  // Whether another process has a file of that name: then O_EXCL refuses.
  if (g_files.pending == File::kAnothers) {
    return FailsWith(Step::kMakeFile, ErrnoToStatus(EEXIST, ""));
  }
  if (absl::Status failed = Any(Step::kMakeFile, "make-file"); !failed.ok()) {
    return failed;
  }
  g_files.pending = File::kOwn;
  return Numbered(kOwnLock);
}

absl::StatusOr<FileDescriptor> OpenTheOld(int flags) {
  Check(flags == O_RDWR, "opened-otherwise");
  // The earlier daemon may remove its file at any time while it runs.
  if (g_files.old_held && Either("removed-before")) {
    g_files.at_device = File::kNone;
  }
  if (g_files.at_device == File::kNone) return ErrnoToStatus(ENOENT, "");
  if (Either("open-old")) {
    return FailsWith(Step::kOpenOld, AnyErrnoBut(ENOENT));
  }
  g_files.old_opened = true;
  return Numbered(kOldLock);
}

absl::Status LockTheOld(int operation) {
  if (operation == (LOCK_EX | LOCK_NB)) {
    // The other may have exited since the open, its file removed or not.
    if (g_files.old_held && Either("ended-since")) {
      g_files.old_held = false;
      if (Either("removed-since")) g_files.at_device = File::kNone;
    }
    if (g_files.old_held) return ErrnoToStatus(EWOULDBLOCK, "");
    if (Either("lock-old")) {
      return FailsWith(Step::kLockOld, AnyErrnoBut(EWOULDBLOCK));
    }
    g_files.old_locked = true;
    return absl::OkStatus();
  }
  Check(operation == LOCK_EX, "locked-otherwise");
  ++g_files.waits;
  if (absl::Status failed = Any(Step::kWaitForOld, "wait"); !failed.ok()) {
    return failed;
  }
  // The other has exited, and may have removed its file before.
  g_files.old_held = false;
  g_files.old_locked = true;
  if (Either("removed-as-it-ended")) g_files.at_device = File::kNone;
  return absl::OkStatus();
}

// A removal: any failure is said, but that the name is not there.
absl::Status Remove(File &name) {
  ++g_files.removals;
  g_files.removed_at = ++g_files.events;
  Check(name != File::kAnothers, "removes-anothers");
  if (name == File::kNone) return ErrnoToStatus(ENOENT, "");
  if (Either("remove")) {
    absl::Status failed = AnyErrnoBut(ENOENT);
    g_files.unremoved = Inlined(failed);
    return failed;
  }
  name = File::kNone;
  return absl::OkStatus();
}

}  // namespace

// The texts.

std::string DaemonLockPath(std::string_view device, std::string_view dir) {
  Check(device == kDevice && dir == ".", "another-lock-name");
  return std::string(kDeviceName);
}
std::optional<MountEntry> TopmostMountEntry(std::string_view mountinfo,
                                            std::string_view mountpoint) {
  Check(mountinfo == kTable && mountpoint == kMountPoint,
        "another-mount-asked-for");
  g_mounted.any = Either("mounted");
  if (!g_mounted.any) return std::nullopt;
  MountEntry entry;
  g_mounted.dcfs = Either("a-dcfs");
  g_mounted.same_device = Either("of-the-device");
  // (Of one length whatever they are, as crux copies no text of any length.)
  entry.fstype = "fuse.dcfs";
  if (!g_mounted.dcfs) entry.fstype.front() = 'b';
  entry.device = kDevice;
  if (!g_mounted.same_device) entry.device.front() = 'e';
  return entry;
}

// The linker resolves these names, as the symbols they override.
// NOLINTBEGIN(misc-use-internal-linkage)

// absl::StrFormat: of the lock file's own name alone, whose text is not made.
// An argument is its value, or where that is, and what writes it.
struct FormatArgument {
  uint64_t value;
  const void *absl_nullable writes;
};
std::string
FormatText(const signed char *absl_nonnull, size_t, const FormatArgument *absl_nonnull, size_t) __asm__(
    "_ZN4absl12lts_2026081719str_format_"
    "internal10FormatPackENS1_21UntypedFormatSpecImplENS0_"
    "4SpanIKNS1_13FormatArgImplEEE");
std::string FormatText(const signed char *absl_nonnull format, size_t size,
                       const FormatArgument *absl_nonnull arguments,
                       size_t count) {
  Check(std::string_view(reinterpret_cast<const char *>(format), size) ==
                "pending-%016x%016x.lock" &&
            count == g_files.random.size(),
        "another-name");
  std::span<const FormatArgument> given = SpanOf(arguments, count);
  Check(given[0].value == g_files.random[0] &&
            given[1].value == g_files.random[1],
        "not-the-random-bits");
  return std::string(kPendingName);
}

int *absl_nonnull Errno() __asm__("__errno_location");
int *absl_nonnull Errno() { return &g_files.error; }

// A descriptor closes once, whatever close(2) answers.
absl::Status CloseNumbered(int *absl_nonnull fd) __asm__(
    "_ZN7bedrock8syscalls5closeEONS_14FileDescriptorE");
absl::Status CloseNumbered(int *absl_nonnull fd) {
  auto number = static_cast<size_t>(*fd);
  *fd = -1;
  Check(number < kDescriptors && g_files.closed_at[number] == 0,
        "closed-twice");
  g_files.closed_at[number] = ++g_files.events;
  if (!Either("close")) return absl::OkStatus();
  absl::Status failed = AnyErrno();
  g_files.unclosed[number] = Inlined(failed);
  return failed;
}
// (Its header's library is only for those that take a lock:
// dcfs/flock_users.txt.)
absl::Status Flock(const FileDescriptor &fd, int operation) __asm__(
    "_ZN4dcfs8syscalls5flockERKN7bedrock14FileDescriptorEi");
absl::Status Flock(const FileDescriptor &fd, int operation) {
  if (NumberOf(fd) == kOldLock) {
    Check(IsOpen(fd, kOldLock), "locks-what-is-closed");
    return LockTheOld(operation);
  }
  Check(IsOpen(fd, kOwnLock), "locks-what-is-closed");
  Check(operation == (LOCK_EX | LOCK_NB), "locked-otherwise");
  if (absl::Status failed = Any(Step::kLockOwn, "lock-own"); !failed.ok()) {
    return failed;
  }
  g_files.own_locked = true;
  return absl::OkStatus();
}

// getrandom(2) of the C library, which bedrock's wrapper calls: a template of
// its header.
ssize_t RandomBits(void *absl_nonnull buffer, size_t size,
                   unsigned int flags) __asm__("getrandom");
ssize_t RandomBits(void *absl_nonnull buffer, size_t size, unsigned int flags) {
  auto &bits = *static_cast<std::array<uint64_t, 2> *absl_nonnull>(buffer);
  Check(size == sizeof(bits) && flags == 0, "other-bits");
  if (absl::Status failed = Any(Step::kRandom, "random"); !failed.ok()) {
    g_files.error = StatusToErrno(failed);
    return -1;
  }
  g_files.random = {Any64("high"), Any64("low")};
  bits = g_files.random;
  return static_cast<ssize_t>(size);
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs

namespace bedrock {

absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dir, std::string_view path,
                                             int flags, mode_t mode) {
  if (dir.descriptor() == nullptr) {
    dcfs::Check(path == dcfs::kDirectoryPath, "opens-another");
    return dcfs::OpenTheDirectory(flags);
  }
  if (dcfs::IsOpen(*dir.descriptor(), dcfs::kProc)) {
    return dcfs::OpenTheTable(path, flags);
  }
  dcfs::Check(dcfs::InLockDirectory(dir), "opens-elsewhere");
  if (path == dcfs::kPendingName) return dcfs::MakeTheFile(flags, mode);
  dcfs::Check(path == dcfs::kDeviceName, "opens-another");
  return dcfs::OpenTheOld(flags);
}

absl::StatusOr<size_t> BackingRead(const FileDescriptor &fd,
                                   void *absl_nonnull buf, size_t count) {
  dcfs::DaemonFilesGhost &ghost = dcfs::g_files;
  dcfs::Check(dcfs::IsOpen(fd, dcfs::kMountTable) && count >= 1,
              "reads-another");
  if (absl::Status failed = dcfs::Any(dcfs::Step::kReadTable, "read");
      !failed.ok()) {
    return failed;
  }
  if (ghost.reads == dcfs::kTableReads || dcfs::Either("its-end")) {
    ghost.end_read = true;
    return 0;
  }
  ++ghost.reads;
  auto &bytes =
      *static_cast<std::array<char, dcfs::kMostOfARead> *absl_nonnull>(buf);
  bytes[0] = static_cast<char>(dcfs::Any32("byte"));
  ghost.table[ghost.table_size++] = bytes[0];
  if (count < bytes.size() || dcfs::Either("a-short-read")) return 1;
  bytes[1] = static_cast<char>(dcfs::Any32("second-byte"));
  ghost.table[ghost.table_size++] = bytes[1];
  return bytes.size();
}

absl::Status BackingRenameat2(DirFd from, std::string_view old_name, DirFd to,
                              std::string_view new_name, unsigned int flags) {
  dcfs::DaemonFilesGhost &ghost = dcfs::g_files;
  dcfs::Check(dcfs::InLockDirectory(from) && dcfs::InLockDirectory(to) &&
                  old_name == dcfs::kPendingName &&
                  new_name == dcfs::kDeviceName && flags == 0,
              "renamed-otherwise");
  dcfs::Check(ghost.own_locked && ghost.closed_at[dcfs::kOwnLock] == 0,
              "appears-unlocked");
  dcfs::Check(ghost.at_device == dcfs::File::kNone ||
                  (ghost.old_locked && ghost.closed_at[dcfs::kOldLock] == 0),
              "renamed-over-anothers");
  if (absl::Status failed = dcfs::Any(dcfs::Step::kRename, "rename");
      !failed.ok()) {
    return failed;
  }
  ghost.at_device = dcfs::File::kOwn;
  ghost.pending = dcfs::File::kNone;
  return absl::OkStatus();
}

absl::Status BackingUnlinkat(DirFd dir, std::string_view path, int flags) {
  dcfs::Check(dcfs::InLockDirectory(dir) && flags == 0, "removes-elsewhere");
  dcfs::DaemonFilesGhost &ghost = dcfs::g_files;
  if (path == dcfs::kDeviceName) return dcfs::Remove(ghost.at_device);
  dcfs::Check(path == dcfs::kPendingName, "removes-another");
  return dcfs::Remove(ghost.pending);
}

namespace syscalls {

absl::Status mkdir(std::string_view path, mode_t mode) {
  // chosen: root's alone, as every unmount waits for a file there.
  constexpr mode_t kRootsAlone = 0700;
  dcfs::Check(path == dcfs::kDirectoryPath && mode == kRootsAlone,
              "another-directory");
  if (dcfs::Either("there-already")) {
    dcfs::g_files.directory = true;
    return ErrnoToStatus(EEXIST, "");
  }
  if (dcfs::Either("mkdir")) {
    return dcfs::FailsWith(dcfs::Step::kMakeDirectory,
                           dcfs::AnyErrnoBut(EEXIST));
  }
  dcfs::g_files.directory = true;
  return absl::OkStatus();
}

absl::StatusOr<std::string> realpath(std::string_view path) {
  dcfs::Check(path == dcfs::kMountPoint, "another-path");
  if (absl::Status failed = dcfs::Any(dcfs::Step::kResolve, "resolve");
      !failed.ok()) {
    return failed;
  }
  return std::string(dcfs::kCanonical);
}

}  // namespace syscalls
}  // namespace bedrock
