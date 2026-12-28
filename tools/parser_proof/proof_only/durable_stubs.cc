// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The calls that make changes durable, for the proofs of the functions of
// dcfs/backing.cc that make them. Each stub gives any answer that its call may,
// for any state the backing filesystem may be in then, and keeps what is truly
// on the disk (durable_ghost.h): a 0 is not taken for that.
//
// The kernel is not proved: each rule is beside the kernel facts case that pins
// it, or the lines it was read from. A rule that says when a call fails is an
// assumption; that one succeeds never is, since each may fail at any time.
#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "tools/parser_proof/durable_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

DurableGhost g_durable;

namespace {

// All metadata is on the disk, but for a block whose failure a sync was told of
// before: no later one writes it or says so (told_before).
void MakeDurable() { g_durable.durable = !g_durable.told_before; }

// Whether a harness says what happens to the filesystem, which then does.
bool AsTold() {
  if (!g_durable.choice.told) return false;
  if (g_durable.choice.write_fails) g_durable.data_error = true;
  return true;
}

bool Fails(const void *absl_nonnull name) {
  const SyncChoice &choice = g_durable.choice;
  return choice.told ? choice.fails : Either(name);
}

}  // namespace

void World() {
  DurableGhost &g = g_durable;
  if (AsTold()) return;
  if (!g.lost && Either("the-filesystem-fails")) {
    g.lost = true;
    if (g.MayBeSilent() && Either("silently")) {
      g.silent = true;
    } else if (Either("goes-read-only")) {
      g.read_only = true;
    } else {
      g.stopped = true;
    }
  }
  // The error of a file's data waits for the next syncfs by dcfs's descriptor.
  if (Either("a-write-fails")) g.data_error = true;
  if (!Either("remount")) return;
  if (!g.read_only) {
    // A remount read-only first writes all metadata there is, or is refused
    // (fs/ext4/super.c:__ext4_remount, fs/xfs/xfs_super.c:xfs_remount_ro), or a
    // failed commit stops the filesystem (fs/btrfs/super.c:btrfs_remount_ro;
    // all Linux v6.12 and v6.18). It tells nobody of a file's data that it
    // could not write (fs/fs-writeback.c:sync_inodes_sb returns nothing): the
    // syncfs does, as above. Here a stopped one may be made read-only too.
    if (!g.lost) MakeDurable();
    g.read_only = true;
  } else if (!g.lost) {
    g.read_only = false;
  } else if (g.MayBeSilent()) {
    // An ext4 looks for a shutdown, not for a journal that aborted while idle
    // (__ext4_remount: ext4_forced_shutdown in v6.12, ext4_emergency_state in
    // v6.18); of an unknown type nothing is assumed.
    g.read_only = false;
    g.silent = true;
  }
  // A btrfs refuses it after an error (btrfs_remount_rw: BTRFS_FS_ERROR). An
  // xfs does not look (xfs_remount_rw), but one that has shut down was not made
  // read-only (xfs_remount_ro: its sync_filesystem fails); both v6.12 and
  // v6.18.
}

void AnySource(const FileDescriptor &root) {
  DurableGhost &g = g_durable;
  g.root = &root;
  uint32_t scheme = Any32("scheme");
  Assume(scheme <= static_cast<uint32_t>(SyncScheme::kOneCommitProvedLater));
  g.scheme = static_cast<SyncScheme>(scheme);
  g.syncfs_says_stopped = Either("syncfs-says-stopped");
  g.syncfs_leaves_commits = Either("syncfs-leaves-commits");
  // An xfs's syncfs does on every kernel that dcfs runs on (from 5.17:
  // BackingFilesystemFor). Of another the fsync of the root would not tell.
  Assume(g.scheme != SyncScheme::kEachObjectAndAsk || g.syncfs_says_stopped);
  // NFS alone, which is synced object by object.
  Assume(!g.syncfs_leaves_commits || g.scheme == SyncScheme::kEachObject);
  // Of a filesystem with no journal alone. An xfs shuts down if its log cannot
  // be written (fs/xfs/xfs_log.c:xlog_ioend_work), and a block that fails to
  // reach its place is in the log till it does, or the xfs shuts down
  // (fs/xfs/xfs_buf.c:xfs_buf_ioend_handle_error); a btrfs's and an ext4's
  // commit that fails stops them (Linux v6.12 and v6.18).
  g.told_before = g.scheme == SyncScheme::kEachObject && Either("told-before");
  World();
}

namespace {

absl::Status Refuse() {
  absl::Status error = AnyErrno();
  if (!g_durable.refused) g_durable.refusal = CarriedErrno(error);
  g_durable.refused = true;
  return error;
}

// Whether a sync that begins now writes anything: one of a read-only superblock
// returns at once (fs/sync.c:sync_filesystem, Linux v6.18).
bool Writes() { return !g_durable.lost && !g_durable.read_only; }

void CheckRoot(const FileDescriptor &fd) {
  Check(g_durable.starting || &fd == g_durable.root, "another-descriptor");
}

}  // namespace

absl::Status FsyncOfAnObject() {
  World();
  // An xfs's directory's returns 0 all the same.
  // Pinned: XfsLogFailureFactsTest.ADirectoryFsyncAnswersZeroAfterASyncfsFailed
  if (g_durable.stopped && g_durable.scheme != SyncScheme::kEachObjectAndAsk) {
    return AnyErrno();
  }
  if (Either("fsync-of-an-object")) return AnyErrno();
  if (Writes()) MakeDurable();
  return absl::OkStatus();
}

// It stands for a member.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
absl::StatusOr<const FileDescriptor *absl_nonnull> MountFds::Get() const {
  if (Either("no-source")) return Refuse();
  return g_durable.root;
}

}  // namespace dcfs

namespace bedrock {

// syncfs(2). One that fails may have used up the error of a file's data.
// Pinned: BtrfsAbortFactsTest.StartSyncAndStatvfsSayStoppedWaitSyncDoesNot
// Pinned: NfsFactsTest.AnEvictedInodeTakesItsCommitErrorWithIt
absl::Status BackingSyncfs(const FileDescriptor &fd) {
  dcfs::DurableGhost &g = dcfs::g_durable;
  dcfs::CheckRoot(fd);
  g.syncfs_asked = true;
  dcfs::World();
  // Of a read-only one, stopped or not, it returns before it looks
  // (fs/sync.c:sync_filesystem), but for the error of a file's data, which it
  // tells of any, once a descriptor (fs/sync.c:syncfs, s_wb_err; Linux v6.18).
  bool unheard = g.data_error;
  g.data_error = false;
  bool says = g.stopped && !g.read_only && g.syncfs_says_stopped;
  if (says || unheard || dcfs::Fails("syncfs")) {
    g.syncfs_failed = true;
    return dcfs::Refuse();
  }
  if (!dcfs::Writes()) return absl::OkStatus();
  if (g.syncfs_leaves_commits && !g.on_its_way) {
    g.on_its_way = true;
  } else {
    dcfs::MakeDurable();
  }
  return absl::OkStatus();
}

// fsync(2) of the root. Of an ext4 with a journal it is a commit of all there
// is; of any other it says no more than that the filesystem has not stopped.
// Pinned: AppendFactsTest.TheRootsFsyncKeepsTheAppendWithDioreadNolock
absl::Status BackingFsync(const FileDescriptor &fd) {
  dcfs::CheckRoot(fd);
  dcfs::World();
  if (dcfs::g_durable.stopped || dcfs::Either("fsync")) return dcfs::Refuse();
  if (dcfs::Writes() &&
      dcfs::g_durable.scheme == dcfs::SyncScheme::kOneCommitProvedLater) {
    dcfs::MakeDurable();
  }
  return absl::OkStatus();
}

}  // namespace bedrock

namespace dcfs {

// The linker resolves the names that are given by `__asm__`, and each returns
// the type that its symbol returns.
// NOLINTBEGIN(misc-use-internal-linkage,modernize-use-string-view)

// absl::StatusOr<struct statvfs> as it lies in memory (io_stubs.cc, RawStat).
struct RawStatvfs {
  uintptr_t status;
  struct statvfs value;
};
struct RawStatx {
  uintptr_t status;
  struct statx value;
};

RawStatvfs AnyStatvfs(const FileDescriptor &) __asm__(
    "_ZN7bedrock15BackingFstatvfsERKNS_14FileDescriptorE");
RawStatvfs AnyStatvfs(const FileDescriptor &fd) {
  CheckRoot(fd);
  World();
  RawStatvfs raw = {.status = Inlined(absl::OkStatus()), .value = {}};
  uint64_t others = Any64("mount-flags") & ~uint64_t{ST_RDONLY};
  raw.value.f_flag = others | (g_durable.read_only ? ST_RDONLY : 0);
  if (Either("fstatvfs")) {
    raw.status = Inlined(Refuse());
  } else if (g_durable.read_only) {
    g_durable.found_read_only = true;
  }
  return raw;
}

// The root's statx: EIO of an xfs that has shut down
// (fs/xfs/xfs_iops.c:xfs_vn_getattr, Linux v6.18).
RawStatx RootStatx(DirFd, std::string_view, int, unsigned int) __asm__(
    "_ZN7bedrock12BackingStatxENS_5DirFdENSt3__117basic_string_viewIcNS1_11ch"
    "ar_traitsIcEEEEij");
RawStatx RootStatx(DirFd dir, std::string_view path, int flags, unsigned int) {
  bool root = g_durable.starting || dir.descriptor() == g_durable.root;
  Check(root && path.empty() && flags == AT_EMPTY_PATH, "another-descriptor");
  World();
  RawStatx raw = {.status = Inlined(absl::OkStatus()), .value = {}};
  raw.value.stx_mode = S_IFDIR;
  raw.value.stx_ino = Any64("inode-number");
  bool shut_down =
      g_durable.stopped && g_durable.scheme == SyncScheme::kEachObjectAndAsk;
  if (g_durable.starting) raw.value.stx_attributes = g_durable.attributes;
  if (shut_down || Either("statx")) {
    raw.status = Inlined(Refuse());
  } else if ((raw.value.stx_attributes & STATX_ATTR_ENCRYPTED) != 0) {
    g_durable.told_of_unkept_names = true;
  }
  return raw;
}

// A line's texts.
std::string DurationText(absl::Duration) __asm__(
    "_ZN4absl12lts_2026081714FormatDurationENS0_8DurationE");
std::string DurationText(absl::Duration) { return {}; }

// A static of a function, made once: there is one thread.
int GuardAcquire(const uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_acquire");
int GuardAcquire(const uint8_t *absl_nonnull guard) {
  return *guard == 0 ? 1 : 0;
}
void GuardRelease(uint8_t *absl_nonnull guard) __asm__("__cxa_guard_release");
void GuardRelease(uint8_t *absl_nonnull guard) { *guard = 1; }
// NOLINTEND(misc-use-internal-linkage,modernize-use-string-view)

// Pinned: BtrfsAbortFactsTest.StartSyncAndStatvfsSayStoppedWaitSyncDoesNot
absl::StatusOr<uint64_t> StartFilesystemCommit(const FileDescriptor &fd) {
  DurableGhost &g = g_durable;
  CheckRoot(fd);
  Check(g.scheme == SyncScheme::kOneCommit, "a-btrfs-call");
  World();
  if (g.lost || Either("start-sync")) return Refuse();
  g.transaction = Any64("transaction");
  g.has_transaction = true;
  // The commit may fail under the call, which answers 0 all the same.
  World();
  return g.transaction;
}

// It returns 0 for a commit that failed.
absl::Status WaitFilesystemCommit(const FileDescriptor &fd,
                                  uint64_t transaction) {
  DurableGhost &g = g_durable;
  CheckRoot(fd);
  Check(g.has_transaction && transaction == g.transaction,
        "another-transaction");
  World();
  if (Either("wait-sync")) return Refuse();
  if (!g.lost) MakeDurable();
  return absl::OkStatus();
}

}  // namespace dcfs

namespace bedrock {

// The error of a write that this descriptor has not heard of, once.
// Pinned: DataErrorFactsTest.ADescriptorHearsOnceOfAnErrorByWaitingForNoPage
absl::Status BackingUnheardError(const FileDescriptor &) {
  if (!dcfs::g_durable.unheard && !dcfs::Fails("sync-file-range")) {
    return absl::OkStatus();
  }
  dcfs::g_durable.unheard = false;
  return dcfs::Refuse();
}

}  // namespace bedrock

namespace dcfs {

// The rows that are there now are what has to be durable: whatever a sync
// before this has written, a change may have come after it.
SyncSnapshot BeginSync(Context &) {
  DurableGhost &g = g_durable;
  if (!g.read_only || g.lost) g.durable = g.on_its_way = false;
  g.snapshot = Any64("snapshot");
  g.has_snapshot = true;
  return {
      .fills = {.seq = g.snapshot}, .seq = g.snapshot, .open_for_write = {}};
}

namespace {

// Not vectorized: crux does not read the shuffles of that.
bool Holds(std::span<const InodeId> ids, InodeId wanted) {
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (InodeId id : ids) {
    if (id == wanted) return true;
  }
  return false;
}

}  // namespace

// (A written file's row, and a failed one, stay whatever is asked:
// kSqlClearSyncedDirty.)
absl::Status ClearDirty(Context &, const SyncSnapshot &synced,
                        std::span<const InodeId> keep,
                        int64_t *absl_nullable cleared) {
  DurableGhost &g = g_durable;
  Check(g.has_snapshot && synced.seq == g.snapshot &&
            synced.fills.seq == g.snapshot,
        "clear-another-snapshot");
  Check(g.durable, "cleared-not-durable");
  for (InodeId id : g.kept) {
    Check(Holds(keep, id), "cleared-while-written");
  }
  if (Either("clear")) return Refuse();
  g.cleared = true;
  if (cleared != nullptr) *cleared = static_cast<int64_t>(Any64("cleared"));
  return absl::OkStatus();
}

// Where the database refuses it, that is remembered (RecordFailures).
absl::Status MarkWrittenFailed(Context &) {
  g_durable.marked = true;
  if (Either("mark")) return AnyErrno();
  return absl::OkStatus();
}

}  // namespace dcfs
