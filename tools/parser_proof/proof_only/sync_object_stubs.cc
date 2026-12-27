// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a sync point asks of one object: its open, its fsync, whether the
// filesystem still runs, and its row's mark or end. Each stub is the contract
// of the function it is linked over: any answer that it may give, failures
// included, and its change of the ghost (sync_object_ghost.h).
#include <asm-generic/errno.h>
#include <fcntl.h>
#include <sys/stat.h>

#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/sync_object_ghost.h"
#include "tools/parser_proof/sync_point_ghost.h"

namespace dcfs {

SyncObjectGhost g_object;

void TimePasses() {
  if (!Either("changed-meanwhile")) return;
  ++g_object.clock;
  g_object.last_change = g_object.clock;
  g_object.uncovered = true;
  if (Either("a-write")) g_object.written_to = true;
}

namespace {

// A status's code as it lies in memory (absl/status/status.h).
constexpr uintptr_t Inlined(int code) {
  return (static_cast<uintptr_t>(code) << 2) + 1;
}

}  // namespace

ObjectSnapshot BeginObjectSync(const Context &) {
  return {.fills = {.seq = g_object.clock}, .seq = g_object.table_clock};
}

// Its descriptor is no number here: there is only the one.
absl::StatusOr<FileDescriptor> OpenNode(Context &, InodeId id, int flags) {
  Check(id == kSyncedObject, "open-inode");
  Check((flags & O_ACCMODE) == O_RDONLY, "open-flags");
  g_object.asked = true;
  ++g_object.opens;
  g_object.flags = flags;
  TimePasses();
  g_object.unopened = Either("open");
  if (!g_object.unopened) return FileDescriptor();
  g_object.may_be_gone = Either("may-be-gone");
  absl::Status failed = AnyErrno();
  // Forgotten, if its handle says ESTALE and it is known to be gone.
  g_object.gone = StatusToErrno(failed) == ESTALE && !g_object.may_be_gone;
  return failed;
}

// The payload that a failure of OpenNode may have, and no other's here.
bool MayBeGone(const absl::Status &) { return g_object.may_be_gone; }

// A 0 covers what was changed before it began. That does not hold alone: a
// write may have failed whose error another descriptor was told, and then this
// one's fsync returns 0. It holds because whoever is told first marks the row
// as failed (MarkSyncFailed): Due passes over such a row, and kSqlClearSynced
// leaves one that is marked while the point waits.
absl::Status FsyncFd(const FileDescriptor &, bool datasync) {
  Check(g_object.asked && !g_object.unopened, "fsync-of-what-is-not-open");
  Check(!datasync, "data-alone");
  g_object.fsynced = true;
  g_object.uncovered = false;
  g_object.runs = false;
  uint64_t began = g_object.clock;
  TimePasses();
  g_object.synced = !Either("fsync");
  if (g_object.synced) {
    g_object.synced_at = began;
    return absl::OkStatus();
  }
  absl::Status failed = AnyErrno();
  g_object.error = StatusToErrno(failed);
  return failed;
}

// Whether the kernel tells of a file's failed write once: of a regular file's
// always, of a directory's on some filesystems.
bool FsyncTellsOnce(const Context &, mode_t mode) {
  g_object.tells_once =
      S_ISREG(mode) || (S_ISDIR(mode) && Either("a-directory-tells-once"));
  return g_object.tells_once;
}

absl::Status CheckStillRunning(Context &) {
  TimePasses();
  g_object.stopped = Either("stopped");
  g_object.runs = !g_object.stopped;
  if (g_object.stopped) return AnyErrno();
  return absl::OkStatus();
}

absl::Status MarkSyncFailed(Context &, InodeId id, int error) {
  Check(id == kSyncedObject, "marked-inode");
  Check(g_object.fsynced && !g_object.synced, "marked-though-synced");
  Check(error == g_object.error, "another-error");
  g_object.statement_failed = Either("mark");
  if (g_object.statement_failed) return AnyErrno();
  g_object.marked = true;
  return absl::OkStatus();
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names.

// absl::StatusOr<bool> as it lies in memory: a failure has the value here too
// (sync_walk_stubs.cc, RawAnswer).
struct RawBool {
  uintptr_t status;
  bool value;
};

// The row goes unless a change began or ended since the snapshot, or the guards
// cannot say. What must be true when it goes is the point's to have seen to.

// Left out: a row that another request has marked as failed meanwhile stays,
// though the answer is true and the point counts it; and a change that has been
// in flight since before the snapshot keeps the row (NoMutationSince).
void Clear(RawBool *absl_nonnull answer, void *absl_nonnull, const ObjectSnapshot &before, InodeId id) __asm__(
    "_ZN4dcfs11ClearSyncedERNS_7ContextERKNS_14ObjectSnapshot"
    "El");
void Clear(RawBool *absl_nonnull answer, void *absl_nonnull,
           const ObjectSnapshot &before, InodeId id) {
  Check(id == kSyncedObject, "cleared-inode");
  bool goes = g_object.last_change <= before.fills.seq &&
              !Either("pruned-since-the-snapshot");
  *answer = {.status = Inlined(0), .value = goes};
  if (!goes) return;
  Check(g_object.synced, "cleared-not-synced");
  Check(g_object.runs, "cleared-though-it-may-have-stopped");
  Check(!g_object.uncovered, "cleared-changed-since-its-fsync");
  g_object.statement_failed = Either("clear");
  if (g_object.statement_failed) {
    answer->status = Inlined(AnyErrno().raw_code());
    return;
  }
  g_object.cleared = true;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
