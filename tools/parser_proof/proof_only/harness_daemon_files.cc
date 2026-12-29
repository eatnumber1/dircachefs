// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The daemon's side of its lock file (dcfs/umount_helper.cc, as it is), for
// crux-llvm, over the stubs of its system calls, of the texts and of the log
// (syscalls_daemon_files.cc, log_ghost_stubs.cc). A run for each PART.
//
// Proved, whatever fails and whatever is in the lock directory:
// - kDirectory: OpenDaemonLockDir makes the directory, for root alone, or finds
//   it there, and opens it. The first failure but EEXIST is the answer.
// - kPrepare: PrepareDaemonFiles makes one file, under a name of 128 random
//   bits, only if no file has that name, and locks it. The answer has it, its
//   name and the directory; dropped, it removes the file while the lock is
//   still held. The first failure is the answer: then the file is gone if it
//   was made, and a file of another process that has the name is left.
// - kPublish: PublishDaemonFiles gives the file, locked already, the name of
//   the mount's device in one rename, and only once no file is there or it has
//   the lock of the one that is. It waits for that lock only where another
//   process holds it, and says so before. The answer has the device, its name
//   and the directory. No code of the daemon closes the file's descriptor, so
//   the lock is held until the process ends. The first failure is the answer:
//   then the pending name is gone, and the file at the device's name is left.
//   The old file's descriptor is closed, and the mount's is not.
// - kRemove: RemoveDaemonFiles removes the file at the device's name, once, by
//   the directory's descriptor, and leaves the lock.
// - kTable: ReadMountinfoAt reads self/mountinfo below the descriptor given, to
//   its end, and gives all of it; or the first failure.
// - kMountPoint: CanonicalMountpoint gives what realpath(3) does. SayMountLeft
//   says that the mount is left only if the topmost mount at the mount point is
//   a dcfs of the daemon's own device.
// - In every part, a removal that fails is a line at WARNING, but where the
//   name is gone already; a close that fails is one too; and there is no other
//   at WARNING or above.
//
// Not covered: what the kernel does: that a descriptor of a directory leads to
// it after a rename of it, that a lock goes with the process
// (kernel_facts_test.cc), that realpath(3) resolves links; how the texts are
// made (DaemonLockPath: mount_dcfs_test.cc; the hexadecimal digits:
// absl::StrFormat); what the topmost mount is (harness_mountinfo.cc); more than
// three reads of the table, of one or two bytes each; several starts at once
// (formal/instance.tla).

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/umount_helper.h"
#include "tools/parser_proof/daemon_files_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/log_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

// ReadMountinfoAt, with its answer where it is to be: clang reads that place
// before the answer is there, though not to any effect, and crux reads nothing
// that was never written.
// NOLINTNEXTLINE(misc-use-internal-linkage): the linker resolves this name
void ReadTableInto(
    void *absl_nonnull answer,
    const FileDescriptor &
        proc) __asm__("_ZN4dcfs15ReadMountinfoAtERKN7bedrock14FileDescriptorE");

namespace {

enum class Part : uint8_t {
  kDirectory,
  kPrepare,
  kPublish,
  kRemove,
  kTable,
  kMountPoint,
};
constexpr Part kPart = Part::PART;

enum class Line : uint8_t { kUnremoved, kUnclosed, kWaiting, kMountLeft };
using enum Line;
constexpr auto kLines = std::to_array<NamedLine>({
    {.level = LogLevel::kWarning, .begins = {}},
    {.level = LogLevel::kError, .begins = {}},
    {.level = LogLevel::kInfo,
     .begins = "The daemon of an earlier mount",
     .says = " is locked); waiting for it to exit"},
    {.level = LogLevel::kInfo,
     .begins = "the mount at ",
     .says = " is left for umount"},
});

int ClosedAt(int number) {
  return g_files.closed_at[static_cast<size_t>(number)];
}
int TimesOf(Line line) { return LineOf(line).times; }

// A failed removal and each failed close is a line, and nothing else is.
void CheckLines() {
  Check(TimesOf(kUnremoved) == (g_files.unremoved != 0 ? 1 : 0) &&
            LineOf(kUnremoved).status == g_files.unremoved,
        "failed-removal-not-said");
  int unclosed = 0;
  for (uintptr_t failed : g_files.unclosed) unclosed += failed != 0 ? 1 : 0;
  Check(TimesOf(kUnclosed) == unclosed && g_log.others == 0, "another-line");
}

// What is added to a step's failure: how that begins, and how the name at its
// end does; none for one that is given as it came.
struct Added {
  char first = 0;
  char last = 0;
};
Added AddedTo(Step step) {
  switch (step) {
    case Step::kMakeDirectory:
      return {.first = 'c', .last = kDirectoryPath.front()};
    case Step::kMakeFile:
      return {.first = 'm', .last = kPendingName.front()};
    case Step::kLockOwn:
      return {.first = 'l', .last = kPendingName.front()};
    case Step::kOpenOld:
      return {.first = 'o', .last = kDeviceName.front()};
    case Step::kLockOld:
      return {.first = 'l', .last = kDeviceName.front()};
    case Step::kWaitForOld:
      return {.first = 'w', .last = kDeviceName.front()};
    case Step::kRename:
      return {.first = 'p', .last = kDeviceName.front()};
    case Step::kNothing:
    case Step::kOpenDirectory:
    case Step::kRandom:
    case Step::kOpenTable:
    case Step::kReadTable:
    case Step::kResolve:
      return {};
  }
}

// The answer is OK, or the first failure, with what step that was.
void CheckAnswer(const absl::Status &answer) {
  bool failed = g_files.failed_step != Step::kNothing;
  Check(answer.ok() == !failed, "answer");
  if (!failed) return;
  const auto &failure =
      *reinterpret_cast<const absl::Status *>(&g_files.failure);
  Check(StatusToErrno(answer) == StatusToErrno(failure), "another-errno");
  Added added = AddedTo(g_files.failed_step);
  Check(g_files.added_first == added.first && g_files.added_last == added.last,
        "step-not-said");
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
}

bool IsAt(const FileDescriptor &fd, int number) {
  return NumberOf(fd) == number && ClosedAt(number) == 0;
}

void ProveDirectory() {
  {
    absl::StatusOr<FileDescriptor> opened = OpenDaemonLockDir(kDirectoryPath);
    CheckAnswer(opened.status());
    Check(!opened.ok() || IsAt(*opened, kLockDirectory), "not-the-directory");
#ifdef VACUITY_ACCEPT
    if (opened.ok()) Check(false, "vacuity-accept");
#endif
  }
  CheckLines();
}

// The file that was made is gone, or its removal failed.
void CheckPendingGone() {
  Check(g_files.pending != File::kOwn || g_files.unremoved != 0,
        "pending-file-left");
}

void ProvePrepare() {
  File there = Either("anothers") ? File::kAnothers : File::kNone;
  g_files.pending = there;
  {
    absl::StatusOr<PendingDaemonFiles> made =
        PrepareDaemonFiles(Numbered(kLockDirectory));
    CheckAnswer(made.status());
    if (made.ok()) {
      Check(g_files.own_locked && IsAt(made->lock, kOwnLock), "not-locked");
      Check(g_files.pending == File::kOwn && g_files.removals == 0 &&
                made->lock_name == kPendingName &&
                IsAt(made->dir, kLockDirectory),
            "not-the-file-made");
#ifdef VACUITY_ACCEPT
      Check(false, "vacuity-accept");
#endif
    }
  }
  CheckPendingGone();
  Check(there != File::kAnothers || g_files.pending == File::kAnothers,
        "removes-anothers");
  Check(g_files.removals == 0 || g_files.removed_at < ClosedAt(kOwnLock),
        "lock-let-go-before-the-name");
  Check(ClosedAt(kLockDirectory) != 0, "directory-kept");
  CheckLines();
}

// The file has the name of the mount's device, and stays locked.
void CheckPublished(const DaemonLock &lock) {
  Check(g_files.at_device == File::kOwn && g_files.pending == File::kNone &&
            g_files.removals == 0,
        "not-at-its-name");
  Check(lock.device == kDevice && lock.lock_name == kDeviceName &&
            IsAt(lock.dir, kLockDirectory),
        "another-lock-told");
}

// `held`: whether another process held the lock of the file that was there: it
// may have removed that itself.
void CheckUnpublished(File there, bool held) {
  CheckPendingGone();
  Check(
      g_files.at_device == there || (held && g_files.at_device == File::kNone),
      "removes-anothers");
  Check(g_files.removed_at < ClosedAt(kOwnLock), "lock-let-go-before-the-name");
}

void ProvePublish() {
  File there = Either("an-old-file") ? File::kAnothers : File::kNone;
  g_files.at_device = there;
  g_files.old_held = there == File::kAnothers && Either("held");
  bool held = g_files.old_held;
  g_files.pending = File::kOwn;
  g_files.own_locked = true;
  DetachedMount mount = {.mount = Numbered(kMount),
                         .device = std::string(kDevice)};
  {
    PendingDaemonFiles pending;
    pending.dir = Numbered(kLockDirectory);
    pending.lock = Numbered(kOwnLock);
    pending.lock_name = std::string(kPendingName);
    absl::StatusOr<DaemonLock> lock =
        PublishDaemonFiles(std::move(pending), mount);
    CheckAnswer(lock.status());
    if (lock.ok()) {
      CheckPublished(*lock);
    } else {
      CheckUnpublished(there, held);
    }
#ifdef VACUITY_ACCEPT
    if (lock.ok() && g_files.waits != 0) Check(false, "vacuity-accept");
#endif
  }
  Check((ClosedAt(kOwnLock) == 0) == (g_files.failed_step == Step::kNothing),
        "lock-let-go");
  Check(g_files.waits == TimesOf(kWaiting) && (held || g_files.waits == 0),
        "wait-not-said");
  Check((ClosedAt(kOldLock) != 0) == g_files.old_opened, "old-file-kept");
  Check(ClosedAt(kMount) == 0, "mount-let-go");
  Check(ClosedAt(kLockDirectory) != 0, "directory-kept");
  CheckLines();
}

void ProveRemove() {
  g_files.at_device = Either("there") ? File::kOwn : File::kNone;
  DaemonLock lock = {.device = std::string(kDevice),
                     .dir = Numbered(kLockDirectory),
                     .lock_name = std::string(kDeviceName)};
  RemoveDaemonFiles(lock);
  Check(g_files.removals == 1, "not-removed");
  Check(IsAt(lock.dir, kLockDirectory), "directory-let-go");
  CheckLines();
#ifdef VACUITY_ACCEPT
  if (g_files.unremoved == 0) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (g_files.unremoved != 0) Check(false, "vacuity-refuse");
#endif
}

void ProveTable() {
  FileDescriptor proc = Numbered(kProc);
  Raw<std::string> answer(Inlined(absl::OkStatus()), "");
  ReadTableInto(&answer, proc);
  auto &text = *reinterpret_cast<absl::StatusOr<std::string> *>(&answer);
  CheckAnswer(text.status());
  Check(IsAt(proc, kProc), "directory-let-go");
  Check(g_files.failed_step == Step::kOpenTable || ClosedAt(kMountTable) != 0,
        "table-kept");
  CheckLines();
  if (g_files.failed_step != Step::kNothing) return;
  Check(g_files.end_read && text->size() == g_files.table_size, "not-all-read");
  int differ = 0;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t at = 0; at < g_files.table_size; ++at) {
    differ |= (*text)[at] ^ g_files.table[at];
  }
  Check(differ == 0, "not-as-read");
#ifdef VACUITY_ACCEPT
  if (g_files.reads == kTableReads) Check(false, "vacuity-accept");
#endif
}

void ProveMountPoint() {
  absl::StatusOr<std::string> path = CanonicalMountpoint(kMountPoint);
  CheckAnswer(path.status());
  Check(!path.ok() || *path == kCanonical, "another-path-told");
  SayMountLeft(kTable, kMountPoint, kDevice);
  bool left = g_mounted.any && g_mounted.dcfs && g_mounted.same_device;
  Check(TimesOf(kMountLeft) == (left ? 1 : 0), "mount-left-not-said");
  CheckLines();
#ifdef VACUITY_ACCEPT
  if (left) Check(false, "vacuity-accept");
#endif
}

void Prove() {
  g_log = {.named = kLines};
  if (kPart == Part::kDirectory) ProveDirectory();
  if (kPart == Part::kPrepare) ProvePrepare();
  if (kPart == Part::kPublish) ProvePublish();
  if (kPart == Part::kRemove) ProveRemove();
  if (kPart == Part::kTable) ProveTable();
  if (kPart == Part::kMountPoint) ProveMountPoint();
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
