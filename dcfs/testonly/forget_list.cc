// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/forget_list.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/protocol_events.h"

namespace dcfs {

absl::StatusOr<bool> KernelHoldsInode(Context & /*ctx*/, const Bookkeeping &fs,
                                      const RowKey &key) {
  return key.inode == kRootInode || fs.Lookups(key.inode).has_value();
}

absl::StatusOr<bool> KernelHoldsStub(Context &ctx, const Bookkeeping &fs,
                                     const RowKey &key) {
  ASSIGN_OR_RETURN(
      sqlite3::Statement * stmt,
      ctx.db.Prepared(
          "SELECT id FROM subvolumes WHERE parent = ? AND name = ?"));
  RETURN_IF_ERROR(stmt->BindAll(key.inode, BlobOf(key.name)));
  ASSIGN_OR_RETURN(bool found, stmt->Step());
  bool held = found && fs.Lookups(stmt->Column<InodeId>(0)).has_value();
  RETURN_IF_ERROR(stmt->Reset());
  return held;
}

absl::StatusOr<bool> KernelHoldsAPlaceholder(Context & /*ctx*/,
                                             const Bookkeeping &fs,
                                             const RowKey & /*key*/) {
  std::vector<Ino> held;
  fs.ForEachLookup([&](Ino id, uint64_t /*count*/) {
    if (IsPlaceholderStub(id)) held.push_back(id);
  });
  return !held.empty();
}

absl::Status ForgetInodeRow(Context &ctx, const RowKey &key) {
  return InvalidateInode(ctx, key.inode);
}

absl::Status ForgetAttrs(Context &ctx, const RowKey &key) {
  return MarkAttrsUnknown(ctx, key.inode);
}

absl::Status ForgetXattrSet(Context &ctx, const RowKey &key) {
  return MarkXattrsUnknown(ctx, key.inode);
}

absl::Status ForgetXattrName(Context &ctx, const RowKey &key) {
  return ForgetXattr(ctx, key.inode, key.name);
}

absl::Status ForgetListing(Context &ctx, const RowKey &key) {
  return MarkDirComplete(ctx, key.inode, false);
}

// Not ForgetName, which deletes the row: a listing's cursor is the row's number
// (ListDir), so a name listed again under a new one would come twice to a
// program that is reading the directory, and a refused name's stub goes with
// the row (schema.sql, dentries_refused_deleted).
absl::Status ForgetDentry(Context &ctx, const RowKey &key) {
  std::string names[] = {key.name};
  return MarkUnknown(ctx, key.inode, names);
}

namespace {

absl::Status Run(Context &ctx, std::string_view sql) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, ctx.db.Prepared(sql));
  return stmt->ExecuteOnce();
}

absl::Status Run(Context &ctx, std::string_view sql, InodeId id) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, ctx.db.Prepared(sql));
  RETURN_IF_ERROR(stmt->BindAll(id));
  return stmt->ExecuteOnce();
}

}  // namespace

absl::Status ForgetSymlink(Context &ctx, const RowKey &key) {
  return Run(ctx, "DELETE FROM symlinks WHERE inode = ?", key.inode);
}

absl::Status ForgetHeldCopy(Context &ctx, const RowKey &key) {
  return Run(ctx, "UPDATE held_inodes SET copied = 0 WHERE inode = ?",
             key.inode);
}

absl::Status ForgetDirtyRow(Context &ctx, const RowKey &key) {
  return Run(ctx, "DELETE FROM dirty WHERE inode = ?", key.inode);
}

absl::Status ForgetCleanShutdown(Context &ctx, const RowKey & /*key*/) {
  return SetCleanShutdown(ctx.db, false);
}

absl::Status ForgetSynced(Context &ctx, const RowKey & /*key*/) {
  return SetSyncOwed(ctx.db, true);
}

absl::Status ForgetThatAllAreNamed(Context &ctx, const RowKey & /*key*/) {
  ctx.unnamed_rows = true;
  return SetUnnamedRows(ctx.db);
}

absl::Status ForgetClosedMountpoints(Context &ctx, const RowKey & /*key*/) {
  return Run(ctx, "UPDATE cache_state SET closed_mountpoints = ''");
}

absl::Status ForgetIdMap(Context &ctx, const RowKey & /*key*/) {
  return ForgetSourceIdMap(ctx.db);
}

absl::Status ForgetPinSweep(Context &ctx, const RowKey & /*key*/) {
  return Run(ctx,
             "UPDATE cache_state SET "
             "subvolume_rows_dropped = subvolume_rows_dropped + 1");
}

absl::Status ForgetLastPlaceholder(Context &ctx, const RowKey & /*key*/) {
  return Run(ctx, "UPDATE cache_state SET last_placeholder_id = NULL");
}

namespace {

using Columns = std::vector<std::string_view>;

// The attribute columns inodes, held_inodes and subvolumes share.
const Columns &AttrColumns() {
  static const absl::NoDestructor<Columns> kColumns(
      Columns{"mode", "nlink", "uid", "gid", "rdev", "size", "blocks",
              "blksize", "atime_s", "atime_ns", "mtime_s", "mtime_ns",
              "ctime_s", "ctime_ns", "btime_s", "btime_ns"});
  return *kColumns;
}

Columns Joined(Columns first, const Columns &rest) {
  first.insert(first.end(), rest.begin(), rest.end());
  return first;
}

Columns IdentityColumns() {
  return {"id",       "backing_ino", "backing_gen",
          "fuse_gen", "handle_type", "handle"};
}

Columns InodeColumns() {
  return Joined(
      Joined(IdentityColumns(), {"attrs_valid"}),
      Joined(AttrColumns(), {"xattrs_complete", "removing_only_link"}));
}

Columns StubIdentityColumns() { return {"parent", "name", "id", "fuse_gen"}; }

}  // namespace

ForgetList MakeForgetList() {
  ForgetList list;
  // The row is deleted; the names that led to it become unknown, and the
  // rows that hang from it (directories, symlinks, xattrs, held_inodes)
  // go with it. While a Kept entry holds `id` for every row, no row goes this
  // way, and its attributes and xattrs are forgotten by the two after it.
  list.forgettable.push_back(
      {.table = "inodes", .columns = InodeColumns(), .forget = ForgetInodeRow});
  list.forgettable.push_back(
      {.table = "inodes", .columns = {"attrs_valid"}, .forget = ForgetAttrs});
  list.forgettable.push_back({.table = "inodes",
                              .columns = {"xattrs_complete"},
                              .forget = ForgetXattrSet});
  list.forgettable.push_back(
      {.table = "dentries",
       .columns = {"parent", "name", "state", "inode", "d_ino", "d_type"},
       .forget = ForgetDentry});
  list.forgettable.push_back(
      {.table = "directories",
       .columns = {"inode", "children_complete", "epoch"},
       .forget = ForgetListing});
  list.forgettable.push_back({.table = "symlinks",
                              .columns = {"inode", "target"},
                              .forget = ForgetSymlink});
  list.forgettable.push_back(
      {.table = "xattrs",
       .columns = {"inode", "name", "state", "value", "recorded"},
       .forget = ForgetXattrName});
  list.forgettable.push_back({.table = "held_inodes",
                              .columns = Joined({"copied"}, AttrColumns()),
                              .forget = ForgetHeldCopy});
  list.forgettable.push_back({.table = "dirty",
                              .columns = {"inode", "reason", "seq", "carried",
                                          "needs", "untold", "fuse_gen"},
                              .forget = ForgetDirtyRow});
  list.forgettable.push_back({.table = "cache_state",
                              .columns = {"clean_shutdown"},
                              .forget = ForgetCleanShutdown});
  list.forgettable.push_back({.table = "cache_state",
                              .columns = {"sync_owed"},
                              .forget = ForgetSynced});
  // A file's attributes are then recorded only once a name of it is known.
  list.forgettable.push_back({.table = "cache_state",
                              .columns = {"unnamed_rows"},
                              .forget = ForgetThatAllAreNamed});
  // The next start syncs once, and forgets what no name leads to.
  list.forgettable.push_back({.table = "cache_state",
                              .columns = {"closed_mountpoints"},
                              .forget = ForgetClosedMountpoints});
  // The next start forgets every owner.
  list.forgettable.push_back({.table = "cache_state",
                              .columns = {"source_id_map"},
                              .forget = ForgetIdMap});
  // The next sweep asks of every pin (DirCacheFS::SweepPins).
  list.forgettable.push_back({.table = "cache_state",
                              .columns = {"subvolume_rows_dropped"},
                              .forget = ForgetPinSweep});
  list.forgettable.push_back({.table = "cache_state",
                              .columns = {"last_placeholder_id"},
                              .forget = ForgetLastPlaceholder});
  // Three harms, so three entries: each holds without the others. A clean
  // row that the kernel does not hold and nobody has a handle of has no
  // harm that is known: a new row for the object shows the same st_ino,
  // which is the backing's.
  list.kept.push_back(
      {.table = "inodes",
       .columns = {"id"},
       .predicate = "EXISTS (SELECT 1 FROM dirty WHERE dirty.inode = "
                    "inodes.id)",
       .reason = "the dirty row names the object by this id: a new row for the "
                 "object has another, says clean, and nothing marks it unless "
                 "its directory is dirty too",
       .harm = "a chmod, dcfs forgets, a stat, the power fails: after the boot "
               "the stat shows the mode that the disk never had"});
  list.kept.push_back(
      {.table = "inodes",
       .columns = IdentityColumns(),
       .predicate = "1",
       .held = KernelHoldsInode,
       .reason = "the node id is all the kernel has of an open file or a "
                 "working directory, and only this row leads from it to the "
                 "object",
       .harm = "fstat of an open file, or a stat of \".\", fails with ESTALE"});
  list.kept.push_back(
      {.table = "inodes",
       .columns = IdentityColumns(),
       .predicate = "1",
       .reason = "somebody may have the row's handle (an NFS client, or a "
                 "program by name_to_handle_at), and dcfs cannot know who. A "
                 "promise of dcfs's own keeps the row, not a wrong answer: "
                 "README.md, \"Its file handles stay valid across daemon "
                 "restarts\", and docs/design.md, \"Safe NFS export\". russ, "
                 "2026-12-25, asked whether dcfs keeps the README's promise "
                 "that NFS clients' handles stay valid: \"Yes, that's a firm "
                 "requirement.\" That the row may therefore not be forgotten "
                 "is our conclusion, not his words",
       .harm = "an NFS client gets a stale handle for a file that is there, "
               "where the node id is not made from the inode number "
               "(RecordByNumber makes such a row again)"});
  list.kept.push_back(
      {.table = "cache_state",
       .columns = {"id", "schema_version", "source_identity"},
       .predicate = "1",
       .reason =
           "what the database is a cache of, and in which form: the start "
           "can only refuse one that does not say",
       .harm = "the next start refuses the mount, or, if it did not, would "
               "serve one file system's names and handles as another's"});
  list.kept.push_back(
      {.table = "cache_state",
       .columns = {"boot_id", "mount_id"},
       .predicate = "1",
       .reason = "without them a start takes the backing for another instance, "
                 "which knows of no earlier failed write (ReviseNeeds clears "
                 "dirty.untold). Every row, though the harm needs a failed "
                 "write: they are written at a start only, so a write that "
                 "fails after they went finds them gone",
       .harm =
           "a write of a file fails on the disk, dcfs starts again, and the "
           "program's fsync returns 0"});
  list.kept.push_back(
      {.table = "cache_state",
       .columns = {"last_placeholder_id"},
       // The placeholders' ids are the negative ones from -2^62 up
       // (IsPlaceholderStub).
       .predicate = "EXISTS (SELECT 1 FROM subvolumes "
                    "WHERE subvolumes.id >= -4611686018427387904)",
       .reason = "the next placeholder would get the id of one that is there",
       .harm = "two directories of a btrfs snapshot have one inode number, and "
               "once one is looked up, fstat of a descriptor of the other "
               "fails with EIO"});
  // The kernel tells the two by the generation, so no name moves to the
  // wrong one: the inode it held turns bad (fs/fuse/inode.c:fuse_iget,
  // Linux v7.3).
  // Pinned: KernelFactsFuseRequestsTest.AGenerationTellsTwoInodesApart
  list.kept.push_back(
      {.table = "cache_state",
       .columns = {"last_placeholder_id"},
       .predicate = "1",
       .held = KernelHoldsAPlaceholder,
       .reason = "the kernel may still hold an id whose row went, and the next "
                 "placeholder would get it: once nobody holds one and no row "
                 "has one, the number may go",
       .harm = "a program has the directory open: its fstat shows another "
               "directory's owner and times, and EIO once that one is looked "
               "up"});
  list.kept.push_back(
      {.table = "kept_rows",
       .columns = {"inode"},
       .predicate = "1",
       .reason = "nothing reads or writes the table any more: no function "
                 "forgets it",
       .harm = "none (the table goes with schema 22)"});
  list.kept.push_back(
      {.table = "subvolumes",
       .columns = Joined(StubIdentityColumns(), AttrColumns()),
       .predicate = "1",
       .held = KernelHoldsStub,
       .reason = "the kernel holds the stub's node id, which only this row "
                 "answers for (StubEntry)",
       .harm = "fstat of an open descriptor of a subvolume's directory fails "
               "with ESTALE"});
  list.kept.push_back(
      {.table = "subvolumes",
       .columns = StubIdentityColumns(),
       .predicate = "1",
       .reason = "somebody may have the stub's handle: the promise of the "
                 "entry of inodes (russ, 2026-12-25, asked whether dcfs keeps "
                 "the README's promise that NFS clients' handles stay valid: "
                 "\"Yes, that's a firm requirement.\"). docs/design.md and "
                 "README.md promise a subvolume's handle after a wipe too",
       .harm = "an NFS client gets a stale handle for a subvolume's directory "
               "that is there: until its parent is listed again, or, for a "
               "snapshot's placeholder, whose generation is drawn, for good"});
  list.kept.push_back(
      {.table = "dirty",
       .columns = {"inode", "reason", "seq", "carried", "needs", "untold",
                   "fuse_gen"},
       .predicate = "needs = 3 OR EXISTS (SELECT 1 FROM inodes "
                    "WHERE inodes.id = dirty.inode)",
       .reason = "it alone says that the disk may not have what the cache "
                 "shows; needs = 3 and untold, that a write failed, which the "
                 "kernel says once",
       .harm = "after a power loss a stat shows a size, a mode or an access "
               "time that the disk never had; an fsync returns 0 for data that "
               "could not be written"});
  list.kept.push_back(
      {.table = "held_inodes",
       .columns = {"inode", "written"},
       .predicate = "1",
       .reason =
           "it alone tells the next start that a file was open, or mapped "
           "for writing, when dcfs died: that a program may still write "
           "it through the dead mount, and that its last stores may not "
           "be on the disk",
       .harm = "dcfs is killed and started again while a program has the file "
               "mapped: what the program stores then never shows in the file's "
               "mtime"});
  list.kept.push_back(
      {.table = "held_mounts",
       .columns = {"connection"},
       .predicate = "1",
       .reason = "it alone tells the next start where to look for a dead mount "
                 "that a program still uses",
       .harm = "as held_inodes': the size and mtime of a file that is written "
               "through the dead mount stay as the start read them"});
  // On an NFS source alone: the others have none.
  list.kept.push_back(
      {.table = "hidden_name_key",
       .columns = {"id", "key"},
       .predicate = "1",
       .reason = "it alone tells a hidden name of dcfs's from a user's file, "
                 "and a name made with it may be at the server",
       .harm = "a removed file is there again, as .dcfs-removed-..."});
  list.kept.push_back(
      {.table = "cache_state",
       .columns = {"missed_boot_id"},
       .predicate = "1",
       .reason = "it alone says that an earlier run on this boot had another "
                 "cache, whose removals this one was not told of",
       .harm = "a stat shows a link too many for a file whose other name the "
               "client removes later, and a listing's times move"});
  list.kept.push_back(
      {.table = "cache_state",
       .columns = {"made_on_boot"},
       .predicate = "1",
       .reason = "it alone says that no dirty row tells of the writes that "
                 "failed before the cache was made",
       .harm = "after a power loss a stat shows a size, a mode or a name that "
               "the disk never had"});
  list.kept.push_back(
      {.table = "noted_directories",
       .columns = {"seq", "handle_type", "handle", "boot_id", "connection"},
       .predicate = "1",
       .reason = "it alone tells the next start where hidden names may be, "
                 "and of which mount",
       .harm = "dcfs is killed and started again: a removed file keeps its "
               "space, and a stat of its other name counts a link too many, "
               "until somebody lists the directory"});
  list.kept.push_back(
      {.table = "taken_name",
       .columns = {"id", "handle_type", "handle", "name", "hidden_name"},
       .predicate = "1",
       .reason = "it alone says which name a file has to get back",
       .harm = "dcfs is killed between the two requests of a rename over a "
               "file: neither file has the name after the start"});
  list.kept.push_back(
      {.table = "late_objects",
       .columns = {"handle_type", "handle", "ino", "changed", "boot_id"},
       .predicate = "1",
       .reason = "it alone says what the server may still change for a run "
                 "that was killed",
       .harm = "dcfs is killed in a change and started again twice: a stat "
               "shows for good what the file was before the change"});
  // Only the row's deletion: ForgetAttrs may go on, and the kept row answers
  // the next stat with the later time (row F4074).
  list.kept.push_back(
      {.table = "inodes",
       .columns = {"id"},
       // The smallest int64 is the marker of a stamp DropAtimeStamp took; a row
       // never filled has no mode.
       .predicate = "(mode & 61440) IN (16384, 40960) "
                    "AND atime_s <> -9223372036854775808",
       .reason = "dcfs stamps the access time of a directory or symlink itself "
                 "(a listing, a read of a link) and the backing does not have "
                 "it, and the row cannot tell a stamped time from the "
                 "source's, so every such row, its attributes valid or "
                 "unknown, is kept",
       .harm =
           "a program lists a directory, dcfs forgets its row, and the next "
           "stat shows the access time from before the listing"});
  return list;
}

const ForgetList &TheForgetList() {
  static const absl::NoDestructor<ForgetList> kList(MakeForgetList());
  return *kList;
}

CacheMarks MakeCacheMarks() {
  CacheMarks list;
  auto read_again = [&](std::string_view table,
                        std::vector<std::string_view> columns,
                        std::string_view condition = "") {
    list.marks.push_back({.table = table,
                          .columns = std::move(columns),
                          .kind = MarkKind::kReadAgain,
                          .condition = condition});
  };
  auto bookkeeping =
      [&](std::string_view table, std::vector<std::string_view> columns,
          std::string_view why, std::string_view condition = "") {
        list.marks.push_back({.table = table,
                              .columns = std::move(columns),
                              .kind = MarkKind::kOwnBookkeeping,
                              .condition = condition,
                              .why = why});
      };
  auto only_here = [&](std::string_view table,
                       std::vector<std::string_view> columns,
                       std::string_view fact, std::string_view condition = "") {
    list.marks.push_back({.table = table,
                          .columns = std::move(columns),
                          .kind = MarkKind::kOnlyHere,
                          .condition = condition,
                          .fact = fact});
  };
  bookkeeping("cache_state", {"id", "schema_version"},
              "the format of this database");
  bookkeeping("cache_state", {"source_identity"},
              "which source these rows are of");
  bookkeeping("cache_state", {"clean_shutdown", "boot_id", "mount_id"},
              "whether these rows can be trusted; a fresh cache has none");
  bookkeeping("cache_state", {"sync_owed"},
              "a fresh cache owes one sync, so it is set again");
  bookkeeping("cache_state", {"unnamed_rows"},
              "whether files' rows have to be asked for their side; a fresh "
              "cache has none that do");
  bookkeeping("cache_state", {"subvolume_rows_dropped"},
              "a counter for this run's sweep");
  bookkeeping("cache_state", {"last_placeholder_id"},
              "keeps ids apart within one cache; what a client loses is H1b");
  bookkeeping("cache_state", {"source_id_map"},
              "whether these rows' owners can be trusted; a fresh cache has "
              "none");
  bookkeeping("cache_state", {"closed_mountpoints"},
              "what was already forgotten from these rows");
  read_again("inodes", {"id", "fuse_gen"}, "made from the inode number");
  only_here("inodes", {"id", "fuse_gen"}, "H1", "of the other filesystems");
  read_again("inodes", {"backing_ino", "backing_gen", "handle_type", "handle"});
  bookkeeping("inodes", {"attrs_valid", "xattrs_complete"},
              "whether the columns beside it are current");
  read_again("inodes", {"mode", "nlink", "uid", "gid", "rdev", "size", "blocks",
                        "blksize", "mtime_s", "mtime_ns", "ctime_s", "ctime_ns",
                        "btime_s", "btime_ns"});
  only_here("inodes", {"atime_s", "atime_ns"}, "H2",
            "of directories and symlinks, which dcfs stamps");
  read_again("inodes", {"atime_s", "atime_ns"}, "of the other kinds");
  bookkeeping("inodes", {"removing_only_link"},
              "an unfinished removal, for recovering these rows");
  bookkeeping("kept_rows", {"inode"},
              "which of these rows a start could not decide");
  only_here("dentries", {"rowid"}, "H3");
  read_again("dentries",
             {"parent", "name", "state", "inode", "d_ino", "d_type"});
  read_again("subvolumes", {"id", "fuse_gen"}, "of a real subvolume's");
  only_here("subvolumes", {"id", "fuse_gen"}, "H1b", "of a placeholder's");
  read_again("subvolumes",
             {"parent", "name", "mode", "nlink", "uid", "gid", "rdev", "size",
              "blocks", "blksize", "atime_s", "atime_ns", "mtime_s", "mtime_ns",
              "ctime_s", "ctime_ns", "btime_s", "btime_ns"});
  bookkeeping("directories", {"inode", "children_complete", "epoch"},
              "what is known of these listings");
  read_again("symlinks", {"inode", "target"});
  read_again("xattrs", {"inode", "name", "state", "value"});
  bookkeeping("xattrs", {"recorded"}, "which write left the row unknown");
  bookkeeping("dirty", {"inode", "reason", "seq", "carried"},
              "which of these rows a power loss may have made wrong; a fresh "
              "cache owes a sync instead");
  bookkeeping("dirty", {"needs"}, "see H4 for the failed one",
              "of the values other than 3 (failed)");
  only_here("dirty", {"needs"}, "H4", "of the value 3 (failed)");
  only_here("dirty", {"untold"}, "H5");
  bookkeeping("dirty", {"fuse_gen"}, "whose failure the row still tells of");
  only_here("held_inodes", {"inode", "written"}, "H6");
  bookkeeping("held_inodes",
              {"copied", "mode", "nlink", "uid", "gid", "rdev", "size",
               "blocks", "blksize", "atime_s", "atime_ns", "mtime_s",
               "mtime_ns", "ctime_s", "ctime_ns", "btime_s", "btime_ns"},
              "the row as it was at the open");
  only_here("held_mounts", {"connection"}, "H6");
  only_here("hidden_name_key", {"key"}, "H7");
  bookkeeping("hidden_name_key", {"id"}, "that there is one row at most");
  bookkeeping("cache_state", {"missed_boot_id"},
              "whether these rows can be trusted; a fresh cache doubts until "
              "the next boot");
  bookkeeping("cache_state", {"made_on_boot"},
              "whether another boot can trust these rows; of a fresh cache it "
              "cannot");
  only_here("noted_directories",
            {"handle_type", "handle", "boot_id", "connection"}, "H7");
  bookkeeping("noted_directories", {"seq"}, "the order of these rows");
  only_here("taken_name", {"handle_type", "handle", "name", "hidden_name"},
            "H7");
  bookkeeping("taken_name", {"id"}, "that there is one row at most");
  only_here("late_objects",
            {"handle_type", "handle", "ino", "changed", "boot_id"}, "H7");

  auto defect = [&](std::string_view id, std::vector<std::string_view> columns,
                    std::string_view row, std::string_view difference) {
    list.facts.push_back({.id = id,
                          .columns = std::move(columns),
                          .difference = difference,
                          .standing = Defect{.row = row}});
  };
  list.facts.push_back(
      {.id = "H1",
       .columns = {"inodes.id", "inodes.fuse_gen"},
       .difference =
           "after the cache is deleted an NFS client's file handle, which "
           "carries the node id and generation, is ESTALE where these are not "
           "the filesystem's own",
       .standing = Allowed{
           .words = "For a tmpfs source the cache can be the source of truth "
                    "for handles too. In general any backing that the handle "
                    "cannot fit in the inode + generation is acceptable.",
           .date = "2026-12-26",
           .file = "docs/manual.md",
           .heading = "Exporting over NFS",
           .paragraph = "**If the cache database is deleted**"}});
  defect("H1b", {"subvolumes.id", "subvolumes.fuse_gen"}, "F3148",
         "the same for a snapshot's placeholder");
  list.facts.push_back(
      {.id = "H2",
       .columns = {"inodes.atime_s", "inodes.atime_ns"},
       .difference =
           "after the cache is deleted, the access time of a listed "
           "directory or a read symlink may be the source's own, and nothing "
           "else differs",
       .standing = Allowed{
           .words =
               "it's ok with me because (1) cache loss should be rare, and "
               "(2) the alternative would involve writing to the disk, which "
               "would spin it up in the course of normal daily operation, "
               "and avoiding those \"normal daily operation spinups\" is "
               "more important to me than atime inaccuracy in the case of "
               "cache loss (as long as we document it).",
           .date = "2026-12-25",
           .file = "docs/manual.md",
           .heading = "Wiping the cache of one instance",
           .paragraph = "The access times that dcfs stamped for directories "
                        "and symlinks go with the cache"}});
  defect("H3", {"dentries.rowid"}, "F3149",
         "an NFS client in the middle of a listing goes on with a cookie of "
         "the old cache: names twice, or missed");
  defect("H4", {"dirty.needs"}, "F4199",
         "a write failed, so it may never reach the disk while the kernel "
         "shows it; a fresh cache records it as current where the filesystem "
         "cannot be asked: ext4 of data it found no blocks for, and a "
         "filesystem that dcfs has no choices for");
  defect("H5", {"dirty.untold"}, "F3152",
         "the next fsync says OK where it had to tell the error");
  defect("H6",
         {"held_inodes.inode", "held_inodes.written", "held_mounts.connection"},
         "F3153",
         "a program goes on using a file through a dead mount; a fresh cache "
         "does not know, records the file's attributes and answers with them "
         "after they changed");
  list.facts.push_back(
      {.id = "H7",
       .columns = {"hidden_name_key.key", "noted_directories.handle_type",
                   "noted_directories.handle", "noted_directories.boot_id",
                   "noted_directories.connection", "taken_name.handle_type",
                   "taken_name.handle", "taken_name.name",
                   "taken_name.hidden_name", "late_objects.handle_type",
                   "late_objects.handle", "late_objects.ino",
                   "late_objects.changed", "late_objects.boot_id"},
       .difference =
           "over an NFS source, after a kill and the deletion of the cache, a "
           "removed file is an ordinary one named .dcfs-removed-..., one that "
           "was being replaced may have no other name, and until the next boot "
           "a stat may show a file as it was before the change that the kill "
           "cut off",
       .standing = Allowed{
           .words = "Just put it in the main db. We're accepting being the "
                    "source-of-truth for some things with NFS already (e.g. "
                    "handles), so there's no reason to make it separate.",
           .date = "2026-12-28",
           .file = "docs/nfs-source.md",
           .heading = "What the names of removed files cannot hide",
           .paragraph = "**Do not delete the cache of an NFS source after "
                        "dcfs was killed.**"}});
  return list;
}

const CacheMarks &TheCacheMarks() {
  static const absl::NoDestructor<CacheMarks> kMarks(MakeCacheMarks());
  return *kMarks;
}

absl::StatusOr<sqlite3::Connection> OpenSchema(std::string_view script) {
  ASSIGN_OR_RETURN(sqlite3::Connection conn,
                   sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
  RETURN_IF_ERROR(
      Migrate(conn, RootIdentity{.backing_ino = 2, .backing_gen = 0}));
  if (!script.empty()) {
    RETURN_IF_ERROR(conn.ExecScript(script));
  }
  return conn;
}

namespace {

constexpr std::string_view kWhatToDo =
    "Add a Forgettable entry (a function that forgets the row to unknown, "
    "and what claims completeness over it) or a Kept entry (a predicate for "
    "the rows that may not go, the reason and the harm in a user's terms) "
    "to dcfs/testonly/forget_list.cc; the reviewer of the change judges Kept "
    "entries.";

using SchemaColumns =
    absl::btree_map<std::string, absl::btree_set<std::string>>;

absl::StatusOr<SchemaColumns> ReadSchemaColumns(sqlite3::Connection &conn) {
  SchemaColumns schema;
  ASSIGN_OR_RETURN(
      sqlite3::Statement * names,
      conn.Prepared("SELECT name FROM sqlite_schema WHERE type = 'table' "
                    "AND name NOT LIKE 'sqlite_%'"));
  std::vector<std::string> tables;
  RETURN_IF_ERROR(names->ForEachRow([&](sqlite3::Statement &row) {
    tables.push_back(row.Column<std::string>(0));
    return absl::OkStatus();
  }));
  for (const std::string &table : tables) {
    ASSIGN_OR_RETURN(
        sqlite3::Statement * info,
        conn.Prepared(absl::StrCat("PRAGMA table_xinfo(\"", table, "\")")));
    absl::btree_set<std::string> &columns = schema[table];
    RETURN_IF_ERROR(info->ForEachRow([&](sqlite3::Statement &row) {
      columns.insert(row.Column<std::string>(1));
      return absl::OkStatus();
    }));
  }
  return schema;
}

// Notes `columns` of `table` as covered, refusing what the schema lacks.
void Cover(const SchemaColumns &schema, std::string_view table,
           const Columns &columns, std::string_view what,
           absl::btree_set<std::string> &covered,
           std::vector<std::string> &refusals) {
  auto found = schema.find(table);
  if (found == schema.end()) {
    refusals.push_back(absl::StrCat(what, " names the table ", table,
                                    ", which the schema does not have. "
                                    "Remove or correct the entry."));
    return;
  }
  if (columns.empty()) {
    refusals.push_back(absl::StrCat(what, " names no column of ", table,
                                    ". Name the columns one by one."));
  }
  for (std::string_view column : columns) {
    if (!found->second.contains(column)) {
      refusals.push_back(absl::StrCat(
          what, " names the column ", table, ".", column,
          ", which the schema does not have. Remove or correct the entry."));
      continue;
    }
    covered.insert(absl::StrCat(table, ".", column));
  }
}

void CheckForgettables(const SchemaColumns &schema,
                       std::span<const Forgettable> forgettable,
                       absl::btree_set<std::string> &covered,
                       std::vector<std::string> &refusals) {
  size_t n = 0;
  for (const Forgettable &entry : forgettable) {
    std::string what =
        absl::StrCat("Forgettable entry ", ++n, " (", entry.table, ")");
    Cover(schema, entry.table, entry.columns, what, covered, refusals);
    if (!entry.forget) {
      refusals.push_back(absl::StrCat(what, " has no forget function."));
    }
  }
}

absl::Status CheckPredicate(sqlite3::Connection &conn, const Kept &entry,
                            std::string_view what,
                            std::vector<std::string> &refusals) {
  if (entry.predicate.empty()) {
    refusals.push_back(absl::StrCat(what, " has an empty predicate."));
    return absl::OkStatus();
  }
  absl::StatusOr<sqlite3::Statement *> prepared = conn.Prepared(absl::StrCat(
      "SELECT 1 FROM \"", entry.table, "\" WHERE (", entry.predicate, ")"));
  if (!prepared.ok()) {
    refusals.push_back(absl::StrCat(
        what, " has a predicate SQLite does not prepare: ", prepared.status()));
  }
  return absl::OkStatus();
}

absl::Status CheckKepts(sqlite3::Connection &conn, const SchemaColumns &schema,
                        std::span<const Kept> kept,
                        absl::btree_set<std::string> &covered,
                        std::vector<std::string> &refusals) {
  size_t n = 0;
  for (const Kept &entry : kept) {
    std::string what = absl::StrCat("Kept entry ", ++n, " (", entry.table, ")");
    Cover(schema, entry.table, entry.columns, what, covered, refusals);
    if (entry.reason.empty()) {
      refusals.push_back(absl::StrCat(what, " has an empty reason."));
    }
    if (entry.harm.empty()) {
      refusals.push_back(
          absl::StrCat(what,
                       " has an empty harm: say what a program sees "
                       "go wrong if such a row went."));
    }
    if (schema.contains(entry.table)) {
      RETURN_IF_ERROR(CheckPredicate(conn, entry, what, refusals));
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<std::vector<std::string>> CheckForgetList(
    sqlite3::Connection &conn, std::span<const Forgettable> forgettable,
    std::span<const Kept> kept) {
  ASSIGN_OR_RETURN(SchemaColumns schema, ReadSchemaColumns(conn));
  std::vector<std::string> refusals;
  absl::btree_set<std::string> covered;
  CheckForgettables(schema, forgettable, covered, refusals);
  RETURN_IF_ERROR(CheckKepts(conn, schema, kept, covered, refusals));
  for (const auto &[table, columns] : schema) {
    for (const std::string &column : columns) {
      if (!covered.contains(absl::StrCat(table, ".", column))) {
        refusals.push_back(absl::StrCat(table, ".", column,
                                        " has no entry in the forget list. ",
                                        kWhatToDo));
      }
    }
  }
  return refusals;
}

namespace {

// The tables whose implicit rowid has a mark (a column "rowid").
constexpr std::array<std::string_view, 1> kRowidTables = {"dentries"};

constexpr std::string_view kWhatToDoMarks =
    "Add a ColumnMark in dcfs/testonly/forget_list.cc: kReadAgain if a start "
    "with no cache gets it again from the backing, kOwnBookkeeping (with a "
    "why) if it means nothing without this cache, kOnlyHere (naming a Fact) "
    "if a program or a client sees a difference.";

constexpr std::string_view kFollowups = "docs/plan/followups/";

using MarksOfColumn = absl::btree_map<std::string, std::vector<ColumnMark>>;

std::string ColumnKey(std::string_view table, std::string_view column) {
  return absl::StrCat(table, ".", column);
}

// How the mark is called in a refusal.
std::string NameOf(const ColumnMark &mark) {
  return mark.columns.empty()
             ? absl::StrCat("The mark of ", mark.table)
             : absl::StrCat("The mark of ",
                            ColumnKey(mark.table, mark.columns.front()));
}

bool HasColumn(const SchemaColumns &schema, std::string_view table,
               std::string_view column) {
  auto found = schema.find(table);
  if (found == schema.end()) {
    return false;
  }
  if (column == "rowid") {
    return absl::c_linear_search(kRowidTables, table);
  }
  return found->second.contains(column);
}

// Notes where each mark's columns are, refusing the columns that are not
// there and the marks with no column, no why or no fact.
MarksOfColumn CollectMarks(const SchemaColumns &schema,
                           std::span<const ColumnMark> marks,
                           std::vector<std::string> &refusals) {
  MarksOfColumn by_column;
  for (const ColumnMark &mark : marks) {
    std::string name = NameOf(mark);
    if (mark.columns.empty()) {
      refusals.push_back(absl::StrCat(name, " names no column."));
    }
    for (std::string_view column : mark.columns) {
      if (!HasColumn(schema, mark.table, column)) {
        refusals.push_back(absl::StrCat(
            name, " names ", ColumnKey(mark.table, column),
            ", which the schema does not have. Remove or correct the mark."));
        continue;
      }
      by_column[ColumnKey(mark.table, column)].push_back(mark);
    }
    if (mark.kind == MarkKind::kOwnBookkeeping && mark.why.empty()) {
      refusals.push_back(absl::StrCat(
          name, " has an empty why: say what it means only with this cache."));
    }
    if (mark.kind == MarkKind::kOnlyHere && mark.fact.empty()) {
      refusals.push_back(absl::StrCat(name, " names no fact."));
    }
  }
  return by_column;
}

// Every column has a mark, and one with two has a condition on each.
void CheckMarkCoverage(const SchemaColumns &schema,
                       const MarksOfColumn &by_column,
                       std::vector<std::string> &refusals) {
  std::vector<std::string> keys;
  for (const auto &[table, columns] : schema) {
    for (const std::string &column : columns) {
      keys.push_back(ColumnKey(table, column));
    }
  }
  for (std::string_view table : kRowidTables) {
    keys.push_back(ColumnKey(table, "rowid"));
  }
  for (const std::string &key : keys) {
    auto found = by_column.find(key);
    if (found == by_column.end()) {
      refusals.push_back(absl::StrCat(key, " has no mark. ", kWhatToDoMarks));
    } else if (found->second.size() > 1 &&
               absl::c_any_of(found->second, [](const ColumnMark &mark) {
                 return mark.condition.empty();
               })) {
      refusals.push_back(absl::StrCat(
          key,
          " has two marks, and each needs a condition in words "
          "(\"of directories and symlinks\", \"of the other kinds\")."));
    }
  }
}

bool IsDate(std::string_view text) {
  constexpr size_t kLength = 10;  // YYYY-MM-DD
  constexpr size_t kAfterYear = 4;
  constexpr size_t kAfterMonth = 7;
  if (text.size() != kLength) {
    return false;
  }
  for (size_t at = 0; at < kLength; ++at) {
    bool dash = at == kAfterYear || at == kAfterMonth;
    if (dash ? text[at] != '-' : (text[at] < '0' || text[at] > '9')) {
      return false;
    }
  }
  return true;
}

// Whether the first line of a follow-up row's file says it is open: its fifth
// tab-separated field starts with "open".
bool RowIsOpen(std::string_view text) {
  constexpr size_t kStatusField = 4;
  std::string_view line = text.substr(0, text.find('\n'));
  std::vector<std::string_view> fields = absl::StrSplit(line, '\t');
  return fields.size() > kStatusField &&
         absl::StartsWith(fields[kStatusField], "open");
}

// Refuses a row that is not an open follow-up row; `what` is the sentence
// that it is for.
void CheckOpenRow(std::string_view what, std::string_view row, RepoFileFn files,
                  std::vector<std::string> &refusals) {
  std::optional<std::string> text =
      files(absl::StrCat(kFollowups, row, ".tsv"));
  if (!text.has_value()) {
    refusals.push_back(
        absl::StrCat(what, row, ", which has no file in ", kFollowups, "."));
  } else if (!RowIsOpen(*text)) {
    refusals.push_back(absl::StrCat(
        what, row, ", which is not open. Open a row, or say who allowed it."));
  }
}

// `text` with each run of white space as one space, so that a paragraph the
// file wraps is found by its words.
std::string OneLine(std::string_view text) {
  return absl::StrJoin(
      absl::StrSplit(text, absl::ByAnyChar(" \t\n"), absl::SkipEmpty()), " ");
}

// The words of a markdown heading line ("### Title" is "Title"); none if the
// line is no heading.
std::optional<std::string_view> HeadingOf(std::string_view line) {
  if (!absl::StartsWith(line, "#")) {
    return std::nullopt;
  }
  return absl::StripAsciiWhitespace(absl::StripLeadingAsciiWhitespace(
      line.substr(std::min(line.find_first_not_of('#'), line.size()))));
}

// The lines under the heading `heading` of a markdown text, up to the next
// heading; none if there is no such heading.
std::optional<std::string> SectionOf(std::string_view text,
                                     std::string_view heading) {
  std::optional<std::string> section;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    std::optional<std::string_view> title = HeadingOf(line);
    if (section.has_value() && title.has_value()) {
      break;
    }
    if (section.has_value()) {
      absl::StrAppend(&*section, line, "\n");
    } else if (title == heading) {
      section = "";
    }
  }
  return section;
}

// Whether a paragraph of `section` (the text between blank lines) starts with
// the words `start`, whatever the file wraps.
bool ParagraphStarts(std::string_view section, std::string_view start) {
  std::string words = OneLine(start);
  if (words.empty()) {
    return false;
  }
  std::vector<std::string_view> paragraphs = absl::StrSplit(section, "\n\n");
  return absl::c_any_of(paragraphs, [&](std::string_view paragraph) {
    return absl::StartsWith(OneLine(paragraph), words);
  });
}

void CheckAllowed(std::string_view what, const Allowed &allowed,
                  RepoFileFn files, std::vector<std::string> &refusals) {
  if (allowed.words.empty()) {
    refusals.push_back(
        absl::StrCat(what, " is allowed with no words: quote russ."));
  }
  if (!IsDate(allowed.date)) {
    refusals.push_back(
        absl::StrCat(what,
                     " is allowed with no date: give the day of his words, "
                     "YYYY-MM-DD."));
  }
  std::optional<std::string> text = files(allowed.file);
  if (!text.has_value()) {
    refusals.push_back(absl::StrCat(what, " is documented in ", allowed.file,
                                    ", which does not exist."));
    return;
  }
  std::optional<std::string> section = SectionOf(*text, allowed.heading);
  if (!section.has_value()) {
    refusals.push_back(
        absl::StrCat(what, " is documented under the heading \"",
                     allowed.heading, "\" of ", allowed.file,
                     ", which it has not. Restore the heading, or correct "
                     "the fact."));
  } else if (!ParagraphStarts(*section, allowed.paragraph)) {
    refusals.push_back(absl::StrCat(
        what, " is documented under the heading \"", allowed.heading, "\" of ",
        allowed.file, ", but under it no paragraph starts with \"",
        allowed.paragraph, "\"."));
  }
}

void CheckStanding(const Fact &fact, RepoFileFn files,
                   std::vector<std::string> &refusals) {
  std::string what = absl::StrCat("Fact ", fact.id);
  if (const Defect *defect = std::get_if<Defect>(&fact.standing)) {
    CheckOpenRow(absl::StrCat(what, " is a defect of "), defect->row, files,
                 refusals);
    return;
  }
  CheckAllowed(what, std::get<Allowed>(fact.standing), files, refusals);
}

// Each kOnlyHere mark names a fact there is.
void CheckFactsAreNamedRight(const CacheMarks &list,
                             std::vector<std::string> &refusals) {
  for (const ColumnMark &mark : list.marks) {
    if (mark.kind == MarkKind::kOnlyHere &&
        !absl::c_any_of(list.facts, [&](const Fact &fact) {
          return fact.id == mark.fact;
        })) {
      refusals.push_back(absl::StrCat(NameOf(mark), " names the fact ",
                                      mark.fact, ", which there is not."));
    }
  }
}

// A fact is named by a kOnlyHere mark of each of its columns.
void CheckFactColumns(const Fact &fact, const MarksOfColumn &by_column,
                      std::vector<std::string> &refusals) {
  for (std::string_view column : fact.columns) {
    auto found = by_column.find(std::string(column));
    if (found == by_column.end() ||
        !absl::c_any_of(found->second, [&](const ColumnMark &mark) {
          return mark.kind == MarkKind::kOnlyHere && mark.fact == fact.id;
        })) {
      refusals.push_back(absl::StrCat("Fact ", fact.id, " names ", column,
                                      ", which no kOnlyHere mark of the fact "
                                      "covers."));
    }
  }
}

// The facts: each is named by a mark, says what is seen, and stands as a
// defect with an open row or as allowed and documented.
void CheckFacts(const CacheMarks &list, const MarksOfColumn &by_column,
                RepoFileFn files, std::vector<std::string> &refusals) {
  CheckFactsAreNamedRight(list, refusals);
  absl::btree_set<std::string_view> seen;
  for (const Fact &fact : list.facts) {
    if (!seen.insert(fact.id).second) {
      refusals.push_back(
          absl::StrCat("Fact ", fact.id,
                       " is given twice: one id is one fact, and a "
                       "fact that takes another column takes it in "
                       "its own columns."));
    }
    if (!absl::c_any_of(list.marks, [&](const ColumnMark &mark) {
          return mark.kind == MarkKind::kOnlyHere && mark.fact == fact.id;
        })) {
      refusals.push_back(
          absl::StrCat("Fact ", fact.id, " is named by no mark."));
    }
    if (fact.difference.empty()) {
      refusals.push_back(absl::StrCat(
          "Fact ", fact.id,
          " has an empty difference: say what a program or a client sees."));
    }
    CheckFactColumns(fact, by_column, refusals);
    CheckStanding(fact, files, refusals);
  }
}

// An unused column's row is open.
void CheckUnused(std::span<const ColumnMark> marks, RepoFileFn files,
                 std::vector<std::string> &refusals) {
  for (const ColumnMark &mark : marks) {
    if (mark.unused_row.empty()) {
      continue;
    }
    std::string name = mark.columns.empty()
                           ? std::string(mark.table)
                           : ColumnKey(mark.table, mark.columns.front());
    CheckOpenRow(absl::StrCat(name, " is unused by "), mark.unused_row, files,
                 refusals);
  }
}

// `row` as the list writes it: fields trimmed, joined by " | ".
std::string NormalRow(std::string_view row) {
  std::vector<std::string> fields;
  for (std::string_view field : absl::StrSplit(row, '|')) {
    fields.emplace_back(absl::StripAsciiWhitespace(field));
  }
  return std::string(
      absl::StripTrailingAsciiWhitespace(absl::StrJoin(fields, " | ")));
}

}  // namespace

std::vector<std::string> FactRows(const CacheMarks &marks) {
  absl::btree_set<std::string> rows;
  for (const ColumnMark &mark : marks.marks) {
    auto fact = absl::c_find_if(
        marks.facts, [&](const Fact &f) { return f.id == mark.fact; });
    if (mark.kind != MarkKind::kOnlyHere || fact == marks.facts.end()) {
      continue;
    }
    std::string_view kind =
        std::holds_alternative<Defect>(fact->standing) ? "defect" : "allowed";
    for (std::string_view column : mark.columns) {
      rows.insert(NormalRow(absl::StrCat(fact->id, "|", kind, "|",
                                         ColumnKey(mark.table, column), "|",
                                         mark.condition)));
    }
  }
  return {rows.begin(), rows.end()};
}

std::vector<std::string> CheckFactList(const CacheMarks &marks,
                                       std::string_view list) {
  absl::btree_set<std::string> listed;
  for (std::string_view line : absl::StrSplit(list, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (!line.empty() && !absl::StartsWith(line, "#")) {
      listed.insert(NormalRow(line));
    }
  }
  std::vector<std::string> in_code = FactRows(marks);
  std::vector<std::string> refusals;
  for (const std::string &row : in_code) {
    if (!listed.contains(row)) {
      refusals.push_back(absl::StrCat(
          "The marks have the fact row \"", row, "\", which ",
          "dcfs/testonly/cache_facts.txt has not. A new row asks for "
          "russ's words (Grows: and a follow-up row that quotes him)."));
    }
  }
  for (const std::string &row : listed) {
    if (!absl::c_linear_search(in_code, row)) {
      refusals.push_back(absl::StrCat(
          "dcfs/testonly/cache_facts.txt has the row \"", row,
          "\", which no fact of the marks has. Delete the row (or restore "
          "the fact)."));
    }
  }
  return refusals;
}

absl::StatusOr<std::vector<std::string>> CheckCacheMarks(
    sqlite3::Connection &conn, const CacheMarks &marks, RepoFileFn files) {
  ASSIGN_OR_RETURN(SchemaColumns schema, ReadSchemaColumns(conn));
  std::vector<std::string> refusals;
  MarksOfColumn by_column = CollectMarks(schema, marks.marks, refusals);
  CheckMarkCoverage(schema, by_column, refusals);
  CheckFacts(marks, by_column, files, refusals);
  CheckUnused(marks.marks, files, refusals);
  return refusals;
}

}  // namespace dcfs
