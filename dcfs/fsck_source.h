// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_FSCK_SOURCE_H_
#define DCFS_FSCK_SOURCE_H_

// fsck.dcfs --with-source (row F3220): compares what the cache would serve
// without asking with what the source has. It reads the whole source by its
// names, each directory once and its objects in the order of their inode
// numbers, through a clone of its mount that moves no access time, and changes
// nothing, neither there nor in the cache.
//
// Compared is only what the cache claims: an attribute, a name or an xattr that
// it does not know says nothing. Nor does a dirty row that the next start makes
// unknown anyway (StartRun), nor what it forgets for the names of
// mountpoints: they are counted. After an unclean stop every dirty row is
// left out so, one that this start carries over (dirty.carried) too, whose
// differences are then missed. An access time and the allocated
// blocks are no difference, as reads and delayed allocation change them
// (ReconcileAttrs), nor is an object that has no row yet.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "dcfs/context.h"

namespace dcfs {

struct SourceToCompare {
  std::string source;
  // The caller holds its instance lock, and has found it undamaged.
  std::string cache_db;
  // The mountpoints= of the next start, which the cache claims nothing
  // below.
  std::vector<std::string> mountpoints;
};

struct SourceComparison {
  int64_t objects = 0;      // that were found and have a row
  int64_t differences = 0;  // each was said
  // Names and directories of the source that could not be read, each said.
  int64_t unread = 0;
  // Objects whose attributes were not compared, as the next start forgets them:
  // for a dirty row, or for a name of mountpoints=. If they were changed,
  // or it is for a name, nothing of them was that can change.
  int64_t left_to_the_start = 0;
  // Rows whose object no name led to. With `unread` not 0, it may be behind
  // what could not be read.
  int64_t nameless_rows = 0;
};

// Compares them, and says each difference and each failed read of the source as
// a line. An error if they cannot be compared: a cache of another source or
// schema, or one an earlier mount of which still lives, through which a program
// may change the source meanwhile.
absl::StatusOr<SourceComparison> CompareWithSource(
    const SourceToCompare &what, absl::FunctionRef<void(std::string_view)> say);

// How many inodes the cache has. For CompareWithSource, and the exhaustive test
// of its statement.
absl::StatusOr<int64_t> CountInodes(Context &ctx);

}  // namespace dcfs

#endif  // DCFS_FSCK_SOURCE_H_
