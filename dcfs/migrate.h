// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_MIGRATE_H_
#define DCFS_MIGRATE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/sqlite.h"
#include "dcfs/cache_mark.h"
#include "dcfs/device_id.h"
#include "dcfs/file_handle.h"
#include "dcfs/handle_identity.h"

namespace dcfs {

// The schema version this build of dcfs creates, one up at each change of
// schema.sql, which needs a step once a release has the version before it
// (kSchemaSteps). Of late: v17 source_identity (v18: its kind); v19
// removing_only_link, `kept_rows`; v20 dirty.needs's failed, dirty.untold; v21
// closed_mountpoints; v22 source_id_map; v23 dirty.fuse_gen, unnamed_rows, and
// nodeids and generations of the backing's (BackingFilesystem::handle_format);
// v24 the mark beside the database (kFirstWithMark); v25 the notes of hidden
// names (kTablesOfNotes); v26 dentries.d_ino and d_type; v27 made_on_boot.
inline constexpr int kSchemaVersion = 27;

// The first schema whose caches have a CacheMark: only of one of those does its
// absence say anything.
inline constexpr int kFirstWithMark = 24;

// The first schema with the notes of hidden names.
inline constexpr int kFirstWithNotes = 25;

// The tables of dcfs/hidden_name_notes.h, which say of the backing filesystem
// what nothing else does: a cold cache takes them over from the one it
// replaces.
inline constexpr std::array<std::string_view, 4> kTablesOfNotes = {
    "hidden_name_key", "noted_directories", "taken_name", "late_objects"};

// What makes a database of schema version `from` one of `from` + 1.
struct SchemaStep {
  int from = 0;
  std::string_view sql;
  // Then, on a source whose handles have a known format, every inode but the
  // root gets the nodeid and the generation that are made of its backing inode
  // number and its handle (kDerivedNodeidBase), and with them the rows that
  // name it. No kernel holds a nodeid at a start; the handles that NFS clients
  // have of v0.3.0 end (russ, 2026-12-26). A row of `dirty` whose inode has
  // none stays as it is: it is of no object that can come back.
  bool gives_derived_nodeids = false;
};

// The steps from the oldest schema whose caches an update keeps to this
// build's, one for each version between: from v0.3.0's, v21, on (russ,
// 2026-12-24: "Yes after v0.3"). dcfs/released_schemas has each
// schema that a release has made, and schema_steps_test holds what the steps
// make of it to schema.sql.
//
// A step runs inside a transaction, with foreign keys on unless one has a
// gives_derived_nodeids, so it cannot rebuild a table that others refer to the
// plain way: DROP TABLE deletes the rows first, and the deletion of `inodes`'s
// takes every name and xattr along.
inline constexpr std::array<SchemaStep, 6> kSchemaSteps = {{
    {.from = 21,
     .sql = "ALTER TABLE cache_state ADD COLUMN source_id_map TEXT"},
    {.from = 22,
     .sql = "ALTER TABLE cache_state ADD COLUMN "
            "unnamed_rows INTEGER NOT NULL DEFAULT 0;"
            "ALTER TABLE dirty ADD COLUMN fuse_gen INTEGER;"
            "CREATE TRIGGER inodes_deleted_dirty AFTER DELETE ON inodes BEGIN "
            "UPDATE dirty SET fuse_gen = OLD.fuse_gen WHERE inode = OLD.id; "
            "END;"
            "CREATE TRIGGER inodes_inserted_dirty AFTER INSERT ON inodes BEGIN "
            "DELETE FROM dirty WHERE inode = NEW.id "
            "AND fuse_gen != NEW.fuse_gen; "
            "END",
     .gives_derived_nodeids = true},
    // Nothing in the database: Migrate makes the mark first.
    {.from = 23, .sql = ""},
    {.from = 24,
     .sql = "ALTER TABLE cache_state ADD COLUMN missed_boot_id TEXT;"
            "CREATE TABLE hidden_name_key ("
            "id INTEGER PRIMARY KEY CHECK (id = 1), "
            "key BLOB NOT NULL) STRICT;"
            "CREATE TABLE noted_directories ("
            "seq INTEGER PRIMARY KEY, "
            "handle_type INTEGER NOT NULL, "
            "handle BLOB NOT NULL, "
            "boot_id TEXT NOT NULL, "
            "connection INTEGER NOT NULL, "
            "UNIQUE (handle_type, handle, boot_id, connection)) STRICT;"
            "CREATE TABLE taken_name ("
            "id INTEGER PRIMARY KEY CHECK (id = 1), "
            "handle_type INTEGER NOT NULL, "
            "handle BLOB NOT NULL, "
            "name BLOB NOT NULL, "
            "hidden_name BLOB NOT NULL) STRICT;"
            "CREATE TABLE late_objects ("
            "handle_type INTEGER NOT NULL, "
            "handle BLOB NOT NULL, "
            "ino INTEGER NOT NULL, "
            "changed INTEGER NOT NULL CHECK (changed IN (0, 1)), "
            "boot_id TEXT NOT NULL, "
            "PRIMARY KEY (handle_type, handle)) STRICT"},
    {.from = 25,
     .sql = "ALTER TABLE dentries ADD COLUMN d_ino INTEGER NULL "
            "CHECK (d_ino IS NULL OR state = 'unknown');"
            "ALTER TABLE dentries ADD COLUMN d_type INTEGER NULL "
            "CHECK (d_type IS NULL OR d_ino IS NOT NULL);"
            "DROP INDEX dentries_unknown;"
            "CREATE INDEX dentries_unknown ON dentries (parent) "
            "WHERE state = 'unknown' AND d_ino IS NULL;"
            "CREATE INDEX dentries_listed ON dentries (parent) "
            "WHERE d_ino IS NOT NULL"},
    // An older cache is not doubted: each would start cold once, for a failed
    // write that hardly one of them has.
    {.from = 26, .sql = "ALTER TABLE cache_state ADD COLUMN made_on_boot TEXT"},
}};

// Whether `steps` go one version at a time and end at `version`.
constexpr bool LeadTo(std::span<const SchemaStep> steps, int version) {
  for (size_t i = 0; i < steps.size(); ++i) {
    int next = i + 1 < steps.size() ? steps[i + 1].from : version;
    if (steps[i].from + 1 != next) return false;
  }
  return true;
}
static_assert(LeadTo(kSchemaSteps, kSchemaVersion));

// The oldest schema whose caches an update to `newest`, which `steps` lead to,
// keeps.
constexpr int OldestKept(int newest, std::span<const SchemaStep> steps) {
  return steps.empty() ? newest : steps.front().from;
}

// Whether that update keeps a cache of the schema `version`, or starts a cold
// one in its place.
constexpr bool IsKept(int64_t version, int newest,
                      std::span<const SchemaStep> steps) {
  return version >= OldestKept(newest, steps) && version <= newest;
}

// The same of a cache of an older schema, in words that complete "the next
// mount ...".
constexpr std::string_view WhatAStartDoes(int64_t version, int newest,
                                          std::span<const SchemaStep> steps) {
  return IsKept(version, newest, steps) ? "brings it up to that"
                                        : "starts it cold";
}

// Brings `db`, of the schema `version`, up by the `steps` from there on, all in
// one transaction with the version it then has: a crash leaves the old schema
// or the new one, and so does a disk with no room for it, which the error then
// says. Writes nothing if there is none. `format` is the source's
// (BackingFilesystem::handle_format).
absl::Status TakeSchemaSteps(sqlite3::Connection &db, int64_t version,
                             std::span<const SchemaStep> steps,
                             std::optional<HandleFormat> format = std::nullopt);

// What a start's probe of SOURCE's root finds (ProbeRoot): the filesystem,
// and the root's backing identity, handle and change time. A fresh cache is
// created with it, and an existing one compared.
struct RootIdentity {
  SourceIdentity source = {};
  uint64_t backing_ino = 0;
  uint64_t backing_gen = 0;
  // The known birth time (KnownBtime; audit F6).
  std::optional<absl::Time> btime = std::nullopt;
  FileHandle handle = {};
  // Empty if SOURCE gives none: no time, or one in second 0 (KnownCtime in
  // backing.cc).
  std::optional<absl::Time> ctime = std::nullopt;
};

// An object of the cache as its row has it.
struct CachedObject {
  FileHandle handle;
  uint64_t ino = 0;
  absl::Time ctime;
};

// What SOURCE has of a CachedObject.
enum class ObjectNow {
  kUnchanged,  // the object, with its row's inode number and change time
  kChanged,    // an object with another
  // Nothing: ESTALE, for one that is gone, another server's, or this one's
  // while it cannot be asked (LookAtObject, dcfs/backing.h); or no change time.
  kNoAnswer,
};

// How many rows a start over an NFS source tries, at most. chosen: one object
// that is as its row has it is proof, and one of the same filesystem fails only
// by itself, so a few are plenty; each may wait for the server.
inline constexpr int kMaxRowsToTry = 16;

// What Migrate asks beside the database. The defaults are for a source with a
// UUID and a cache with no mount to ask after.
struct StartFacts {
  // This start's boot id and the unique mount id of SOURCE's own mount
  // (cache_state has the last start's).
  std::string boot_id = {};
  uint64_t mount_id = 0;
  // The source's (BackingFilesystem::handle_format).
  std::optional<HandleFormat> handle_format = std::nullopt;
  // Looks for `object` on SOURCE.
  absl::FunctionRef<absl::StatusOr<ObjectNow>(const CachedObject &object)>
      look_at = NothingThere;
  // Refuses to replace the existing cache with a cold one; `why` completes "the
  // cache database ..." (RefuseColdStartOverLiveMount, dcfs/held_mounts.h).
  absl::FunctionRef<absl::Status(std::string_view why)> may_start_cold =
      ColdStartIsFine;
  // The mark beside the database; null for none (a unit test's).
  CacheMark *absl_nullable mark = nullptr;

  static absl::StatusOr<ObjectNow> NothingThere(const CachedObject &) {
    return ObjectNow::kNoAnswer;
  }
  static absl::Status ColdStartIsFine(std::string_view) {
    return absl::OkStatus();
  }
};

// What comes before a cache database is deleted, in every message that says to
// delete one: the file holds the record of the FUSE connections of its
// earlier mounts (held_mounts), so a new cache does not know that a program
// may still write through one, and would keep the attributes it changes. A
// lazy unmount (-l) leaves such a program its mount.
inline constexpr std::string_view kUnmountBeforeDeleting =
    "first unmount every dcfs mount of this source (without -l), or reboot";

// How to start over without the cache database `cache_db`: the end of every
// refusal that a cold cache cures.
std::string DeleteDatabaseAdvice(std::string_view cache_db);

// Whether `status`, of a read of an open cache database, says that what it
// holds is not what dcfs writes: SQLite's word (SaysCorrupt), a table or a
// column that is not there, or a value that dcfs's own checks refuse. Every
// other failure (locked, no memory, the disk) says nothing of the database, and
// is no reason to delete it. SQLite may call a failure of the disk damage too
// (SaysCorrupt): fsck.dcfs, which deletes, reads the files whole and looks
// again before it believes that. What stays is an error that passes and comes
// at both looks, and not at the read between them.
bool SaysDamage(const absl::Status &status);

// Why a start over the cache database `cache_db` is refused, from `status`, the
// failure of a read of it: an InvalidArgument (a stored value dcfs never
// writes: the file is damaged, or another program's) as a FailedPrecondition
// that says to delete the file; any other failure, which a new file might not
// cure, as it is.
absl::Status RefuseDamagedDatabase(std::string_view cache_db,
                                   const absl::Status &status);

// Opens the cache database `path` as what serves it has it: with no other
// connection beside it (ConnectionFactory::only_user), which is less work for
// each request. Unavailable, and says so, if another program has it open. First
// puts its log on the disk, which may lack it if a sync of an earlier run
// failed on this boot; an error if it cannot.
absl::StatusOr<sqlite3::Connection> OpenCacheDatabase(std::string path);

// Creates the cache in `db` for `root`, or finds that it is `root`'s and can be
// served; a start does this first. Until then a database is only read, and a
// refused one stays as it was. FailedPrecondition, naming the file and the way
// out, if it holds what no mount can be served over (RefuseDamagedDatabase), or
// is another filesystem's or directory's (docs/design.md, "Whose cache it is").
// A cache of an older schema that is kept (IsKept) takes the steps to this
// build's. One that is not, or one on NFS with nothing to compare, is replaced
// with a cold one if `facts.may_start_cold`, which keeps kTablesOfNotes. A
// cache of no schema with a mark gets `facts.mark`.
absl::Status Migrate(sqlite3::Connection &db, const RootIdentity &root,
                     const StartFacts &facts = {});

// Reads the stored values and root row as a start does, without comparing
// them to a mounted source. The caller has checked the schema and identity.
absl::Status CheckStoredRootAndValues(sqlite3::Connection &db);

// Whether any record of an earlier mount or of hidden names would be
// lost by deleting this database.
absl::StatusOr<bool> HasMountsOrNotes(sqlite3::Connection &db);

// Refuses a cache of this build's schema that is not `root`'s
// (FailedPrecondition), or whose stored values are damaged (InvalidArgument).
// Otherwise whether it is known to be `root`'s: it is, but on NFS, where
// `facts` have to show it.
absl::StatusOr<bool> CheckCacheIsOfSource(sqlite3::Connection &db,
                                          const RootIdentity &root,
                                          const StartFacts &facts);

// --- cache_state accessors ------------------------------------------------
//
// Typed access to the one cache_state row (see schema.sql for what each
// column means and when it is written). The schema must already exist
// (Migrate() succeeded); a missing row is FailedPrecondition (corrupt
// cache).

// The integer as it is stored, so that one of no int is a version this build
// does not know, not another one.
absl::StatusOr<int64_t> GetSchemaVersion(sqlite3::Connection &db);

// cache_state.source_identity, parsed (SourceIdentity::Parse).
absl::StatusOr<SourceIdentity> GetSourceIdentity(sqlite3::Connection &db);

// cache_state.clean_shutdown: whether the last run shut down cleanly (see
// StartRun/FinishRun).
absl::StatusOr<bool> GetCleanShutdown(sqlite3::Connection &db);
absl::Status SetCleanShutdown(sqlite3::Connection &db, bool clean);

// cache_state.boot_id: /proc/sys/kernel/random/boot_id as of the last
// start; nullopt before the first.
absl::StatusOr<std::optional<std::string>> GetBootId(sqlite3::Connection &db);
absl::Status SetBootId(sqlite3::Connection &db, std::string_view boot_id);

// cache_state.mount_id: the unique mount id of SOURCE's mount as of the
// last start; nullopt before the first.
absl::StatusOr<std::optional<uint64_t>> GetMountId(sqlite3::Connection &db);
absl::Status SetMountId(sqlite3::Connection &db, uint64_t mount_id);

// cache_state.sync_owed: whether the start must sync the backing once
// before it caches anything (every fresh database owes it; InitRoot pays
// it and clears it).
absl::StatusOr<bool> GetSyncOwed(sqlite3::Connection &db);
absl::Status SetSyncOwed(sqlite3::Connection &db, bool owed);

// cache_state.made_on_boot: whether the cache was made on the boot of the last
// start, or over what that boot showed (see schema.sql).
absl::StatusOr<bool> GetMadeOnBoot(sqlite3::Connection &db);
absl::Status SetMadeOnBoot(sqlite3::Connection &db,
                           std::optional<std::string_view> made_on);

// cache_state.unnamed_rows: Context::unnamed_rows as the last run left it. Once
// set it stays.
absl::StatusOr<bool> GetUnnamedRows(sqlite3::Connection &db);
absl::Status SetUnnamedRows(sqlite3::Connection &db);

// cache_state.source_id_map, as schema.sql has it. ForgetSourceIdMap makes it
// NULL: by which mapping the cache has its owners is not known.
absl::StatusOr<std::optional<std::string>> GetSourceIdMap(
    sqlite3::Connection &db);
absl::Status SetSourceIdMap(sqlite3::Connection &db, std::string_view id_map);
absl::Status ForgetSourceIdMap(sqlite3::Connection &db);

// cache_state.closed_mountpoints, as schema.sql has it.
absl::StatusOr<std::string> GetClosedMountpoints(sqlite3::Connection &db);
absl::Status SetClosedMountpoints(sqlite3::Connection &db,
                                  std::string_view names);

// The held_mounts table (schema.sql; row F1630): the FUSE connections of
// this cache's runs, which may outlive their run; one more, this run's;
// one fewer (it is gone). Each a single statement. The list is
// InvalidArgument if a row holds no connection number: which mount it stands
// for, perhaps one that still writes, is then unknown.
// HasHeldMounts: whether `db`, of any schema, has the table.
absl::StatusOr<bool> HasHeldMounts(sqlite3::Connection &db);
absl::StatusOr<std::vector<uint32_t>> ListHeldMounts(sqlite3::Connection &db);
absl::Status AddHeldMount(sqlite3::Connection &db, uint32_t connection);
absl::Status RemoveHeldMount(sqlite3::Connection &db, uint32_t connection);

}  // namespace dcfs

#endif  // DCFS_MIGRATE_H_
