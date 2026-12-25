// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_FORGET_LIST_H_
#define DCFS_TESTONLY_FORGET_LIST_H_

// What dcfs may forget (row F3116). The principle: dcfs may forget any cache
// row at any moment, and programs still get right answers. Every table and
// every column of dcfs/schema.sql has an entry here, of one of two kinds:
//
//  - Forgettable: a function over the cache and a row's key that forgets the
//    row to "unknown", together with whatever claims completeness over it
//    (directories.children_complete, inodes.xattrs_complete,
//    inodes.attrs_valid). The product's own function where it has one.
//  - Kept: which rows may not go, the reason, and the harm in a user's terms:
//    what a program sees go wrong. The rows are an SQL predicate's, narrowed
//    by a function over the running daemon where the harm depends on what the
//    kernel holds, which no row says.
//
// In short: attributes, xattrs, names and listings may go at any moment; the
// marks of what the disk may lack may not; an identity stays for a row the
// kernel holds, and for every row by dcfs's promise that handles stay valid.
//
// Whoever adds a table or a column to the schema answers the question here;
// forget_list_test fails until they have. Main judges Kept entries.
//
// A key column names the row, so the entry of the function that forgets the
// row lists it. A Kept entry stops the functions that forget one of its columns
// and no other: a row whose identity is kept still has its attributes
// forgotten. A function's cascades (InvalidateInode removes the rows of
// directories, symlinks, xattrs and held_inodes that hang from the inode) are
// judged by the entries of the tables they reach: a caller checks the Kept
// predicates of those tables too.
//
// A predicate must hold for as long as the harm can come, not only now: the
// harness forgets at one point, and the crash that shows it comes later.
//
// The harness that runs the real daemon, forgets at every point and compares
// with native reads TheForgetList(): for each row, each Forgettable function
// runs unless a Kept entry with one of its columns holds for the row.
//
// What dcfs knows in memory is not in the list: no row can be forgotten that
// was never written. A harness that is to forget it too (all of it at once is
// a restart, which the kernel sees as a dead mount) has these to judge, by the
// names in dcfs/dir_cache_fs.h, dcfs/lifetime_table.h and dcfs/context.h. They
// may not go, and what a program sees if one did:
//
//  - lookups_: which ids the kernel holds. fstat of an open file: ESTALE.
//  - removed_: the only descriptor of an object with no name left. fstat of an
//    open file that was unlinked: ESTALE.
//  - open_files_ and backing_files_: read, write and fsync of an open file
//    fail.
//  - open_for_write_, open_files_held_, written_ and dead_held: that a program
//    may write without dcfs seeing it (mmap, passthrough). A stat shows an old
//    size, mtime or atime after a write.
//  - dirty.write_errors, each open's write_errors_seen, and
//    unrecorded_failures: the kernel reports a failed write once. A later
//    fsync returns 0 for data that is lost.
//  - BackingFile::capability_removed, between the REMOVEXATTR and the SETATTR
//    of one write: a write by root clears the file's set-user-ID bit.
//  - placeholders_: the times a snapshot's placeholder was first shown with
//    (btrfs makes them as it reads the inode). Its mtime moves while a program
//    holds it.
//
// These may go: the fill guards if the floor is raised; dirty.any and
// dirty.atime if they become true; dirty.durable if it is emptied; a sync point
// under way if it starts again. pins_ are opened again when needed, but a pin
// that went lets the disk sleep and wakes it for the next stat.

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sqlite.h"

namespace dcfs {

// Names a row: `inode` is the inodes.id the row is of or under (the parent of
// a dentry), `name` the dentry's or xattr's name where the table has one.
struct RowKey {
  InodeId inode = 0;
  std::string name = std::string();
};

using ForgetFn =
    absl::AnyInvocable<absl::Status(Context &, const RowKey &) const>;

struct Forgettable {
  std::string_view table;
  // The columns the function forgets, by name, one by one.
  std::vector<std::string_view> columns;
  ForgetFn forget;
};

// Whether the running daemon holds the row `key` back, by what `fs` counts
// (ProtocolEvents::CheckRequestBegin hands out both).
using HeldFn = absl::AnyInvocable<absl::StatusOr<bool>(
    Context &, const Bookkeeping &, const RowKey &) const>;

struct Kept {
  std::string_view table;
  std::vector<std::string_view> columns;
  // The rows that may not go, as the WHERE of "SELECT 1 FROM <table> WHERE
  // (<predicate>)"; columns of other tables are reached by a subquery.
  std::string_view predicate;
  // If set, only those of them that it says true of.
  HeldFn held = nullptr;
  std::string_view reason;
  // What a program sees go wrong if such a row went.
  std::string_view harm;
};

struct ForgetList {
  std::vector<Forgettable> forgettable;
  std::vector<Kept> kept;
};

// The list of the product.
const ForgetList &TheForgetList();

// A list of the product's of its own, for a test that replaces an entry.
ForgetList MakeForgetList();

// `held` of the entries of `inodes` and of `subvolumes`: whether the kernel
// holds the row's node id. It reads the lookup count (DirCacheFS::lookups_, by
// Bookkeeping::Lookups), which every open file, working directory, mapping,
// watch and mount point keeps above 0. dcfs counts a lookup before it replies
// and takes it off once it has read the FORGET, so the count is never behind
// the kernel's. The root is held for as long as it is mounted, uncounted.
absl::StatusOr<bool> KernelHoldsInode(Context &ctx, const Bookkeeping &fs,
                                      const RowKey &key);
// `key` is the stub's parent and name; false if there is no such row.
absl::StatusOr<bool> KernelHoldsStub(Context &ctx, const Bookkeeping &fs,
                                     const RowKey &key);
// Of the entry of cache_state.last_placeholder_id: whether the kernel holds any
// placeholder's node id, whether its row is there or went.
absl::StatusOr<bool> KernelHoldsAPlaceholder(Context &ctx,
                                             const Bookkeeping &fs,
                                             const RowKey &key);

// The forget functions by name, for a harness and for the tests of each.
absl::Status ForgetInodeRow(Context &ctx, const RowKey &key);
absl::Status ForgetAttrs(Context &ctx, const RowKey &key);
absl::Status ForgetXattrSet(Context &ctx, const RowKey &key);
absl::Status ForgetXattrName(Context &ctx, const RowKey &key);
absl::Status ForgetListing(Context &ctx, const RowKey &key);
absl::Status ForgetDentry(Context &ctx, const RowKey &key);
absl::Status ForgetSymlink(Context &ctx, const RowKey &key);
// The attributes a held file had when it was opened: its last release then
// marks it as if they had changed.
absl::Status ForgetHeldCopy(Context &ctx, const RowKey &key);
absl::Status ForgetDirtyRow(Context &ctx, const RowKey &key);
// Of cache_state, whose one row `key` need not name. Each to what makes the
// next start, or the next sweep of the pins, do more.
absl::Status ForgetCleanShutdown(Context &ctx, const RowKey &key);
absl::Status ForgetSynced(Context &ctx, const RowKey &key);
absl::Status ForgetClosedMountpoints(Context &ctx, const RowKey &key);
absl::Status ForgetPinSweep(Context &ctx, const RowKey &key);
absl::Status ForgetLastPlaceholder(Context &ctx, const RowKey &key);

// A connection with the real schema (Migrate) and then `script`, which tests
// use to plant a table or column the list does not know.
absl::StatusOr<sqlite3::Connection> OpenSchema(std::string_view script);

// The refusals of `list` against the schema of `conn`, read from SQLite
// itself, each saying what to do; none if the list is right. Refuses a table
// or column with no entry, an entry naming a table or column the schema has
// not, an entry with no column, function, predicate, reason or harm, and a
// predicate SQLite does not prepare.
absl::StatusOr<std::vector<std::string>> CheckForgetList(
    sqlite3::Connection &conn, std::span<const Forgettable> forgettable,
    std::span<const Kept> kept);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_FORGET_LIST_H_
