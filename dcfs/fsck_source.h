// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_FSCK_SOURCE_H_
#define DCFS_FSCK_SOURCE_H_

// fsck.dcfs --with-source (row F3220): compares what the cache would serve
// without asking with what the source has. It reads the whole source by its
// names, each directory once and its objects in the order of their inode
// numbers, through a clone of its mount that moves no access time, and never
// changes it. The cache it changes only where it is to repair.
//
// Compared is only what the cache claims: an attribute, a name or an xattr that
// it does not know says nothing. Nor does a dirty row that the next start makes
// unknown anyway (StartRun), nor what it forgets for the names of
// mountpoints=, nor owners, groups and the values of xattrs where the
// source's mount maps ids otherwise than at the last start, as it forgets those
// (SetWhetherOwnersAreForgotten): they are counted. An access time and the
// allocated blocks are no difference, as reads and delayed allocation change
// them (ReconcileAttrs), nor is an object that has no row yet. A link count
// that is too low is not reported of a row whose attributes are unknown: they
// are read again before anything rests on it, as a mutation looks its name up
// first. With mountpoints= a difference may be reported that the next start
// would mend: on another boot or mount it no longer trusts the names of a row
// with a mutation's mark that was carried (ListNotShownOutside), and the check
// still does. The same goes for the attributes that the next start forgets
// where a full disk kept a read from being recorded (CacheMark). With -y that
// costs one read.
//
// A repair writes only "unknown", never what was read of the source. It deletes
// a row only if its object is certainly gone, so that the file handles of NFS
// clients stay valid (formal/gone_rows.tla, rules 4 to 7): the walk read all of
// the source and led to no name of it, the source is a whole filesystem or
// btrfs subvolume, so that no link can be outside, and the row's handle says
// ESTALE; and the source is synced before. That nothing else writes to the
// source meanwhile is assumed, as ever: the walk could miss the name of an
// object that moves, and if the disk cannot read that object either, its handle
// says ESTALE too. What it is to forget is noted during the walk, which reads
// the cache, and forgotten after it in one durable transaction: a crash leaves
// the cache as it was or repaired. A note takes 40 bytes, and a name of more
// than 22 bytes its own. A symlink's target it cannot make unknown.
//
// A row that cannot be decoded is said, and made unknown too: it stays, but
// where its generation or its handle is lost, without which no file handle
// leads to it, it is deleted.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

struct SourceToCompare {
  std::string source;
  // The caller holds its instance lock, and has found it undamaged.
  std::string cache_db;
  // The mountpoints= of the next start, which the cache claims nothing
  // below.
  std::vector<std::string> mountpoints;
  // Whether to make unknown what differs.
  bool repair = false;
};

struct SourceComparison {
  int64_t objects = 0;      // that were found and have a row
  int64_t differences = 0;  // each was said
  // Those of the differences that a repair can make unknown. None if they are
  // so many that to delete the cache is the cheaper cure (MostRepairs).
  int64_t repairable = 0;
  bool too_many_to_repair = false;
  // Those that one did: all of the repairable or, if it failed or was not
  // asked for, none.
  int64_t repaired = 0;
  absl::Status repair = absl::OkStatus();
  // Names and directories of the source that could not be read, each said.
  int64_t unread = 0;
  // Objects whose attributes were not compared, as the next start forgets them:
  // for a dirty row, for a name of mountpoints=, or all because the
  // source's mount maps ids otherwise than at the last start. Of a changed one,
  // and for a name, nothing else was that can change either. A link count that
  // is too low is still a difference where the start keeps it.
  int64_t left_to_the_start = 0;
  // Rows whose object no name led to. With `unread` not 0, it may be behind
  // what could not be read.
  int64_t nameless_rows = 0;
  // Why none of them may be deleted. Empty if each was judged by its handle:
  // then `gone_rows` of them can be, their object being gone.
  std::string rows_stay = {};
  int64_t gone_rows = 0;
  // All of the gone ones or, if it failed or was not asked for, none. That the
  // source could not be synced keeps only them, and is said in `deletion`; what
  // else fails is in `repair`.
  int64_t deleted_rows = 0;
  absl::Status deletion = absl::OkStatus();
  // An error if the cache's own disk failed to take the repair. A power loss
  // may then leave the cache damaged, which no later sync mends or shows
  // (sqlite3::Connection::StorageFailure): the caller is to delete it, as dcfs
  // sets such a cache aside.
  absl::Status cache_storage = absl::OkStatus();
};

// Compares them, saying each difference and each failed read of the source as a
// line, and then repairs the cache if that is asked. An error if they cannot be
// compared: a cache of another source or schema, or one an earlier mount of
// which still lives, through which a program may change the source meanwhile.
absl::StatusOr<SourceComparison> CompareWithSource(
    const SourceToCompare &what, absl::FunctionRef<void(std::string_view)> say)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// How many inodes the cache has. For CompareWithSource, and the exhaustive test
// of its statement.
absl::StatusOr<int64_t> CountInodes(Context &ctx);
// Calls `visit` with the id of each, in the order of their backing inode
// numbers, in which their handles are opened with the fewest seeks. For the
// same two.
absl::Status ListInodes(Context &ctx,
                        absl::FunctionRef<absl::Status(InodeId)> visit);
// Makes every attribute of the row `id` as in one that never had any, whatever
// they hold. For the same two.
absl::Status ForgetValues(Context &ctx, InodeId id);

}  // namespace dcfs

#endif  // DCFS_FSCK_SOURCE_H_
