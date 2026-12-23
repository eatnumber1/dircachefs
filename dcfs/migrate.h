// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_MIGRATE_H_
#define DCFS_MIGRATE_H_

#include <cstdint>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "dcfs/device_id.h"
#include "dcfs/sqlite.h"

namespace dcfs {

// The schema version this build of dcfs creates. Bump it whenever schema.sql
// changes: a cache of an older version starts fresh (Migrate): no
// migrations before dcfs ships (russ, 2026-12-10). The history: v1 `meta`;
// v2 `cache_state`, the dirty set, dentry states; v3 readdir indexes; v4
// boundary stubs; v5 their nodeids' high-water mark; v6 dirty.atime_only;
// v7 a NULL unknown birth time; v8 `subvolumes` (a placeholder's id in
// cache_state) for `stubs`, and sync_owed; v9 subvolume_rows_dropped; v10
// `held_mounts`; v11 dirty.seq; v12 `held_inodes`; v13 held_mounts by
// connection number alone; v14 cache_state.mount_id and dirty.carried; v15
// held_inodes.written, xattrs.recorded, dirty.reason for its atime_only.
inline constexpr int kSchemaVersion = 15;

// Identifies the root of the cache: the backing filesystem being cached,
// and the backing (ino, generation) of its root directory. Only consulted
// the first time a cache database is created -- see Migrate().
struct RootIdentity {
  DeviceId device_id;
  int64_t fstype = 0;
  uint64_t backing_ino = 0;
  uint64_t backing_gen = 0;
  // The source root's known birth time (KnownBtime), compared by
  // the start's root check, CheckRootMatchesCache (audit F6).
  std::optional<absl::Time> btime;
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

// Why a start over the cache database `cache_db` is refused, from `status`, the
// failure of a read of it: an InvalidArgument (a stored value dcfs never
// writes: the file is damaged, or another program's) as a FailedPrecondition
// that says to delete the file; any other failure, which a new file might not
// cure, as it is.
absl::Status RefuseDamagedDatabase(std::string_view cache_db,
                                   const absl::Status &status);

// Whether `db` is an existing cache of a schema older than this build's, which
// Migrate starts cold.
absl::StatusOr<bool> IsOfOlderSchema(sqlite3::Connection &db);

// Creates or validates the dcfs schema in `db`. An existing database is
// refused (FailedPrecondition, naming the file) before anything in it
// changes if its version is not one this build knows, or if it holds a value
// that no mount can be served over (RefuseDamagedDatabase): the root's FUSE
// generation, a held_mounts row or a flag (clean_shutdown, sync_owed, the
// root's children_complete) out of its range.
//
// First, before it or anything else commits, a TRUNCATE checkpoint
// (Connection::Checkpoint), after which the next commit starts the WAL
// again under new salts: the cache's crash safety needs that of every
// start (migrate.cc says why), so Migrate is the first thing a start does
// with the database it opened.
//
// If `db` is a fresh database (neither a `cache_state` nor a v1 `meta`
// table), this runs schema.sql and seeds it, all inside a single
// transaction:
//   - the cache_state row: schema_version = kSchemaVersion,
//     source_device_id = root.device_id.Serialize(), clean_shutdown 1,
//     boot_id and mount_id NULL.
//   - the source filesystems row (parent_inode/boundary_name NULL).
//   - the root inodes row: id = 1 (FUSE_ROOT_ID), fuse_gen = 0,
//     backing_ino/backing_gen from `root`, attrs_valid 0.
//   - the root directories row (children_complete 0).
//
// If `db` already has a schema of an older version, every table goes and
// the database is created again for `root`, as a fresh one is, in one
// transaction: a cold cache. A version newer than this build's, or garbage,
// is absl::FailedPreconditionError naming both. A database of this build's
// version is validated: the root inode row (id 1) must exist (else
// absl::FailedPreconditionError: corrupt cache). Calling Migrate() again on
// an already-migrated, uncorrupted database is a no-op.
//
// Deliberately does NOT compare `root.device_id` against the stored
// source_device_id -- callers that need to refuse a cache built against a
// different source filesystem should do that themselves, via
// GetSourceDeviceId(), so they can produce a clearer error message than
// this generic function could.
absl::Status Migrate(sqlite3::Connection &db, const RootIdentity &root);

// --- cache_state accessors ------------------------------------------------
//
// Typed access to the one cache_state row (see schema.sql for what each
// column means and when it is written). The schema must already exist
// (Migrate() succeeded); a missing row is FailedPrecondition (corrupt
// cache).

// The integer as it is stored, so that one of no int is a version this build
// does not know, not another one.
absl::StatusOr<int64_t> GetSchemaVersion(sqlite3::Connection &db);

// cache_state.source_device_id, parsed back into a DeviceId.
absl::StatusOr<DeviceId> GetSourceDeviceId(sqlite3::Connection &db);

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
