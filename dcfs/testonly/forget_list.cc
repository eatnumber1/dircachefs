// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/forget_list.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/protocol_events.h"
#include "dcfs/span_of.h"
#include "dcfs/sqlite.h"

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

absl::Status ForgetClosedMountpoints(Context &ctx, const RowKey & /*key*/) {
  return SetClosedMountpoints(ctx.db, {});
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
  list.forgettable.push_back({.table = "dentries",
                              .columns = {"parent", "name", "state", "inode"},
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
  list.forgettable.push_back(
      {.table = "dirty",
       .columns = {"inode", "reason", "seq", "carried", "needs", "untold"},
       .forget = ForgetDirtyRow});
  list.forgettable.push_back({.table = "cache_state",
                              .columns = {"clean_shutdown"},
                              .forget = ForgetCleanShutdown});
  list.forgettable.push_back({.table = "cache_state",
                              .columns = {"sync_owed"},
                              .forget = ForgetSynced});
  // The next start closes them again: a syncfs and a scan, no wrong answer
  // (mountpoints.cc, NoteMountpointsInCache).
  list.forgettable.push_back({.table = "cache_state",
                              .columns = {"closed_mountpoints"},
                              .forget = ForgetClosedMountpoints});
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
       .harm = "an NFS client gets a stale handle for a file that is there"});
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
       .reason = "it is what a recovering start asks about an object a "
                 "removal may have taken: no function forgets it",
       .harm = "DOUBTFUL (the table goes with schema 22): the start no longer "
               "asks whether the object is "
               "gone, so a removed file's name may stay unknown"});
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
       .columns = {"inode", "reason", "seq", "carried", "needs", "untold"},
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
    "to dcfs/testonly/forget_list.cc; Main judges Kept entries.";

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

}  // namespace dcfs
