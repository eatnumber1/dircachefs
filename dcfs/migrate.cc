// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/migrate.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/string_view.h"
#include "dcfs/device_id.h"
#include "dcfs/ret_check.h"
#include "dcfs/schema.h"
#include "dcfs/sql_statements.h"
#include "dcfs/sqlite.h"
#include "dcfs/status.h"
#include "sqlite3.h"

namespace dcfs {

namespace {

// Views the bytes of `s` as a blob for Statement::Bind(). Several schema
// columns that hold raw bytes (e.g. filesystems.device_id) are declared
// BLOB in a STRICT table, which -- unlike an ordinary table -- rejects a
// TEXT value outright rather than coercing it, so these must go through
// the span<uint8_t> Bind() overload rather than the string_view one.
std::span<const uint8_t> AsBlob(const std::string &s) {
  return {reinterpret_cast<const uint8_t *>(s.data()), s.size()};
}

absl::StatusOr<bool> TableExists(sqlite3::Connection &db,
                                 std::string_view name) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlTableExists));
  RETURN_IF_ERROR(stmt->Bind(1, name));
  ASSIGN_OR_RETURN(bool exists, stmt->Step());
  RETURN_IF_ERROR(stmt->Reset());
  return exists;
}

// Whether `db` holds a cache of any version: v1 kept its state in `meta`.
absl::StatusOr<bool> CacheExists(sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(bool has_state, TableExists(db, "cache_state"));
  if (has_state) return true;
  return TableExists(db, "meta");
}

// Runs `sql`, a SELECT of the one cache_state row, and returns read_row(row).
template <typename T, typename Read>
absl::StatusOr<T> ReadCacheState(sqlite3::Connection &db, std::string_view sql,
                                 Read read_row) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(sql));
  ASSIGN_OR_RETURN(bool has_row, stmt->Step());
  if (!has_row) {
    RETURN_IF_ERROR(stmt->Reset());
    return FailedPreconditionErrorBuilder()
           << "Corrupt cache: the cache_state row is missing";
  }
  absl::StatusOr<T> value = read_row(*stmt);
  if (absl::Status reset = stmt->Reset(); !reset.ok()) {
    value = std::move(reset);
  }
  return value;
}

// The path `db` was opened with, empty for an in-memory one.
std::string_view DatabaseFile(sqlite3::Connection &db) {
  return absl::NullSafeStringView(sqlite3_db_filename(db.Get(), "main"));
}

// The schema version of an existing database: cache_state's, or 1 for a
// v1 database (which kept it in its key/value `meta` table instead).
absl::StatusOr<int64_t> ExistingSchemaVersion(sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(bool has_state, TableExists(db, "cache_state"));
  if (has_state) return GetSchemaVersion(db);
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   db.Prepared(kSqlMigrateSelectMetaSchemaVersion));
  ASSIGN_OR_RETURN(bool has_row, stmt->Step());
  std::string value = has_row ? stmt->Column<std::string>(0) : "";
  RETURN_IF_ERROR(stmt->Reset());
  int64_t version = 0;
  if (!absl::SimpleAtoi(value, &version)) {
    return FailedPreconditionErrorBuilder()
           << "Corrupt cache: meta.schema_version is not an integer: '" << value
           << "'";
  }
  return version;
}

absl::StatusOr<bool> RootInodeExists(sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlRootInodeExists));
  ASSIGN_OR_RETURN(bool exists, stmt->Step());
  RETURN_IF_ERROR(stmt->Reset());
  return exists;
}

// A fresh database, for `root`. It owes the backing a sync before the start
// caches anything (cache_state.sync_owed 1; InitRoot pays it): the backing
// may hold changes not yet durable, by an earlier run whose cache was lost
// or poisoned, or by anything at all, and a fresh cache has no dirty set
// to say which, so a fill would make durable what a power loss may undo.
absl::Status CreateSchema(sqlite3::Connection &db, const RootIdentity &root) {
  RETURN_IF_ERROR(db.ExecScript(kSchemaSql));

  std::string device_id_bytes = root.device_id.Serialize();
  ASSIGN_OR_RETURN(sqlite3::Statement * state_stmt,
                   db.Prepared(kSqlCreateSchemaState));
  RETURN_IF_ERROR(state_stmt->Bind(1, kSchemaVersion));
  RETURN_IF_ERROR(state_stmt->Bind(2, AsBlob(device_id_bytes)));
  RETURN_IF_ERROR(state_stmt->ExecuteOnce());

  ASSIGN_OR_RETURN(sqlite3::Statement * fs_stmt,
                   db.Prepared(kSqlCreateSchemaFilesystem));
  RETURN_IF_ERROR(fs_stmt->Bind(1, AsBlob(device_id_bytes)));
  RETURN_IF_ERROR(fs_stmt->Bind(2, root.fstype));
  RETURN_IF_ERROR(fs_stmt->ExecuteOnce());

  ASSIGN_OR_RETURN(sqlite3::Statement * inode_stmt,
                   db.Prepared(kSqlCreateSchemaInode));
  RETURN_IF_ERROR(inode_stmt->Bind(1, AsBlob(device_id_bytes)));
  RETURN_IF_ERROR(inode_stmt->Bind(2, root.backing_ino));
  RETURN_IF_ERROR(inode_stmt->Bind(3, root.backing_gen));
  RETURN_IF_ERROR(inode_stmt->ExecuteOnce());

  ASSIGN_OR_RETURN(sqlite3::Statement * dir_stmt,
                   db.Prepared(kSqlCreateSchemaDirectory));
  return dir_stmt->ExecuteOnce();
}

// Drops every table of `db`, and with them their indexes and triggers: an
// older schema's, so that CreateSchema can start afresh in the same
// transaction. Their rows reference one another (foreign keys, some in a
// cycle), so the checks wait for the commit (defer_foreign_keys), by which
// no table, and so no row, is left to violate one.
absl::Status DropAllTables(sqlite3::Connection &db) {
  RETURN_IF_ERROR(db.ExecScript("PRAGMA defer_foreign_keys = ON"));
  std::vector<std::string> tables;
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlListTables));
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
    tables.push_back(row.Column<std::string>(0));
    return absl::OkStatus();
  }));
  // cache_state last: dropping `subvolumes` (or `dentries`, whose triggers
  // delete from it) fires the trigger that counts the dropped rows in it.
  absl::c_stable_partition(
      tables, [](const std::string &table) { return table != "cache_state"; });
  for (const std::string &table : tables) {
    RETURN_IF_ERROR(db.ExecScript(absl::StrCat(
        "DROP TABLE \"", absl::StrReplaceAll(table, {{"\"", "\"\""}}), "\"")));
  }
  return absl::OkStatus();
}

// An existing database of this build's version is kept; one of an older
// version starts fresh, for `root`: dcfs has no migrations before it ships
// (russ, 2026-12-10, "We haven't shipped dcfs yet, so schema migrations are
// not yet necessary."). A cache is only a cache: a cold one reads the
// backing again. A version newer than this build's, or none, is refused.
absl::Status StartFreshIfOlder(sqlite3::Connection &db,
                               const RootIdentity &root) {
  return db.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(int64_t version, ExistingSchemaVersion(db));
    if (version < 1 || version > kSchemaVersion) {
      return FailedPreconditionErrorBuilder()
             << "dcfs cache schema version mismatch: found " << version
             << ", this build understands 1 through " << kSchemaVersion
             << "; use the dcfs that wrote it; otherwise "
             << DeleteDatabaseAdvice(DatabaseFile(db));
    }
    if (version == kSchemaVersion) return absl::OkStatus();
    LOG(WARNING) << "the cache is of schema version " << version
                 << ", older than this build's " << kSchemaVersion
                 << ": starting a cold cache in its place";
    RETURN_IF_ERROR(DropAllTables(db));
    return CreateSchema(db, root);
  });
}

// Reads the values of an existing database that decide what a whole mount
// serves, for their errors alone: a start that met one later would have
// changed the database already (StartRun), or would mount a root that fails
// every request.
absl::Status CheckStoredValues(sqlite3::Connection &db) {
  RETURN_IF_ERROR(ListHeldMounts(db).status());
  RETURN_IF_ERROR(GetCleanShutdown(db).status());
  RETURN_IF_ERROR(GetSyncOwed(db).status());
  // The root's fuse_gen is read with every read of its row, and its
  // children_complete by every listing of it and every lookup in it of a name
  // the cache does not hold.
  ASSIGN_OR_RETURN(sqlite3::Statement * root,
                   db.Prepared(kSqlRootStoredValues));
  return root->ForEachRow([](sqlite3::Statement &row) -> absl::Status {
    RETURN_IF_ERROR(row.ColumnInRange<uint32_t>(0).status());
    return row.ColumnInRange<bool>(1).status();
  });
}

absl::Status ValidateExistingSchema(sqlite3::Connection &db,
                                    const RootIdentity &root) {
  RETURN_IF_ERROR(StartFreshIfOlder(db, root));

  ASSIGN_OR_RETURN(bool root_exists, RootInodeExists(db));
  if (!root_exists) {
    return FailedPreconditionErrorBuilder()
           << "Corrupt cache: root inode (id 1) is missing";
  }

  return RefuseDamagedDatabase(DatabaseFile(db), CheckStoredValues(db));
}

}  // namespace

absl::StatusOr<bool> IsOfOlderSchema(sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(bool exists, CacheExists(db));
  if (!exists) return false;
  ASSIGN_OR_RETURN(int64_t version, ExistingSchemaVersion(db));
  return version >= 1 && version < kSchemaVersion;
}

std::string DeleteDatabaseAdvice(std::string_view cache_db) {
  return absl::StrCat(kUnmountBeforeDeleting, ", then delete the database ",
                      cache_db, " to start a cold cache");
}

absl::Status RefuseDamagedDatabase(std::string_view cache_db,
                                   const absl::Status &status) {
  if (!absl::IsInvalidArgument(status)) return status;
  return FailedPreconditionErrorBuilder()
         << "Cache database " << cache_db
         << " is damaged, or not dcfs's: it holds a value dcfs never writes ("
         << status << "); " << DeleteDatabaseAdvice(cache_db);
}

absl::Status Migrate(sqlite3::Connection &db, const RootIdentity &root) {
  // First a TRUNCATE checkpoint, before anything commits (these
  // transactions, then StartRun's): it restarts the WAL header with new
  // salts even with no frame to copy (sqlite3.c walRestartHdr), and the
  // next commit writes that header. A transaction recomputed from the
  // recovered database may write the very bytes a commit lost to a power
  // loss wrote; under new salts no frame that loss left can chain from it
  // (formal/cachefs_wal.tla, OpenRestart and CrashSound; formal/README.md,
  // "The cache filesystem's WAL"). One daemon owns the database (main.cc's
  // instance lock), so no reader holds the checkpoint back.
  RETURN_IF_ERROR(db.Checkpoint())
      << "the start's checkpoint of the cache database";
  ASSIGN_OR_RETURN(bool exists, CacheExists(db));
  if (!exists) {
    return db.Transaction(
        [&]() -> absl::Status { return CreateSchema(db, root); });
  }
  return ValidateExistingSchema(db, root);
}

absl::StatusOr<int64_t> GetSchemaVersion(sqlite3::Connection &db) {
  return ReadCacheState<int64_t>(
      db, kSqlGetSchemaVersion,
      [](sqlite3::Statement &row) { return row.Column<int64_t>(0); });
}

absl::StatusOr<DeviceId> GetSourceDeviceId(sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(std::string bytes,
                   ReadCacheState<std::string>(
                       db, kSqlGetSourceDeviceId, [](sqlite3::Statement &row) {
                         std::vector<uint8_t> blob =
                             row.Column<std::vector<uint8_t>>(0);
                         return std::string(blob.begin(), blob.end());
                       }));
  return DeviceId::Parse(bytes);
}

absl::StatusOr<bool> GetCleanShutdown(sqlite3::Connection &db) {
  return ReadCacheState<bool>(
      db, kSqlGetCleanShutdown,
      [](sqlite3::Statement &row) { return row.ColumnInRange<bool>(0); });
}

absl::Status SetCleanShutdown(sqlite3::Connection &db, bool clean) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   db.Prepared(kSqlSetCleanShutdown));
  RETURN_IF_ERROR(stmt->Bind(1, clean));
  RETURN_IF_ERROR(stmt->ExecuteOnce());
  RET_CHECK_EQ(db.Changes(), 1) << "the cache_state row is missing";
  return absl::OkStatus();
}

absl::StatusOr<std::optional<std::string>> GetBootId(sqlite3::Connection &db) {
  return ReadCacheState<std::optional<std::string>>(
      db, kSqlGetBootId, [](sqlite3::Statement &row) {
        return row.Column<std::optional<std::string>>(0);
      });
}

absl::Status SetBootId(sqlite3::Connection &db, std::string_view boot_id) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlSetBootId));
  RETURN_IF_ERROR(stmt->Bind(1, boot_id));
  RETURN_IF_ERROR(stmt->ExecuteOnce());
  RET_CHECK_EQ(db.Changes(), 1) << "the cache_state row is missing";
  return absl::OkStatus();
}

absl::StatusOr<std::optional<uint64_t>> GetMountId(sqlite3::Connection &db) {
  // Stored as SQLite's signed 64-bit INTEGER: a unique mount id starts at
  // 2^31 and counts up by one per mount (fs/namespace.c:mnt_alloc_id), far
  // below 2^63.
  return ReadCacheState<std::optional<uint64_t>>(
      db, kSqlGetMountId, [](sqlite3::Statement &row) {
        std::optional<int64_t> id = row.Column<std::optional<int64_t>>(0);
        return id.has_value()
                   ? std::optional<uint64_t>(static_cast<uint64_t>(*id))
                   : std::nullopt;
      });
}

absl::Status SetMountId(sqlite3::Connection &db, uint64_t mount_id) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlSetMountId));
  RETURN_IF_ERROR(stmt->Bind(1, static_cast<int64_t>(mount_id)));
  RETURN_IF_ERROR(stmt->ExecuteOnce());
  RET_CHECK_EQ(db.Changes(), 1) << "the cache_state row is missing";
  return absl::OkStatus();
}

absl::StatusOr<bool> GetSyncOwed(sqlite3::Connection &db) {
  return ReadCacheState<bool>(db, kSqlGetSyncOwed, [](sqlite3::Statement &row) {
    return row.ColumnInRange<bool>(0);
  });
}

absl::Status SetSyncOwed(sqlite3::Connection &db, bool owed) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlSetSyncOwed));
  RETURN_IF_ERROR(stmt->Bind(1, owed));
  RETURN_IF_ERROR(stmt->ExecuteOnce());
  RET_CHECK_EQ(db.Changes(), 1) << "the cache_state row is missing";
  return absl::OkStatus();
}

absl::StatusOr<bool> HasHeldMounts(sqlite3::Connection &db) {
  return TableExists(db, "held_mounts");
}

absl::StatusOr<std::vector<uint32_t>> ListHeldMounts(sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlListHeldMounts));
  std::vector<uint32_t> connections;
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
    ASSIGN_OR_RETURN(uint32_t connection, row.ColumnInRange<uint32_t>(0));
    connections.push_back(connection);
    return absl::OkStatus();
  }));
  return connections;
}

absl::Status AddHeldMount(sqlite3::Connection &db, uint32_t connection) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlAddHeldMount));
  RETURN_IF_ERROR(stmt->Bind(1, static_cast<int64_t>(connection)));
  return stmt->ExecuteOnce();
}

absl::Status RemoveHeldMount(sqlite3::Connection &db, uint32_t connection) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlRemoveHeldMount));
  RETURN_IF_ERROR(stmt->Bind(1, static_cast<int64_t>(connection)));
  return stmt->ExecuteOnce();
}

}  // namespace dcfs
