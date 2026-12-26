// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/migrate.h"

#include <cstdint>
#include <ctime>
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
#include "absl/time/time.h"
#include "bedrock/ret_check.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "dcfs/device_id.h"
#include "dcfs/file_handle.h"
#include "dcfs/schema.h"
#include "dcfs/sql_statements.h"
#include "dcfs/sqlite.h"
#include "dcfs/time_convert.h"
#include "sqlite3.h"

namespace dcfs {

namespace {

// Views the bytes of `s` as a blob for Statement::Bind(). Several schema
// columns that hold raw bytes (e.g. cache_state.source_identity) are declared
// BLOB in a STRICT table, which -- unlike an ordinary table -- rejects a
// TEXT value outright rather than coercing it, so these must go through
// the span<uint8_t> Bind() overload rather than the string_view one.
std::span<const uint8_t> AsBlob(const std::string &s) { return BlobOf(s); }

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
  absl::StatusOr<T> value = [&]() -> absl::StatusOr<T> {
    ASSIGN_OR_RETURN(bool has_row, stmt->Step());
    if (has_row) return read_row(*stmt);
    return FailedPreconditionErrorBuilder()
           << "Corrupt cache: the cache_state row is missing";
  }();
  // After a Step that failed too (with its error then): a SELECT that is not
  // reset holds its read open.
  absl::Status reset = stmt->Reset();
  if (!reset.ok()) value = std::move(reset);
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

// A fresh database, for `root`. It owes the backing a sync before the start
// caches anything (cache_state.sync_owed 1; InitRoot pays it): the backing
// may hold changes not yet durable, by an earlier run whose cache was lost
// or poisoned, or by anything at all, and a fresh cache has no dirty set
// to say which, so a fill would make durable what a power loss may undo.
absl::Status CreateSchema(sqlite3::Connection &db, const RootIdentity &root) {
  RETURN_IF_ERROR(db.ExecScript(kSchemaSql));

  std::string source_identity = root.source.Serialize();
  ASSIGN_OR_RETURN(sqlite3::Statement * state_stmt,
                   db.Prepared(kSqlCreateSchemaState));
  RETURN_IF_ERROR(state_stmt->Bind(1, kSchemaVersion));
  RETURN_IF_ERROR(state_stmt->Bind(2, AsBlob(source_identity)));
  RETURN_IF_ERROR(state_stmt->ExecuteOnce());

  ASSIGN_OR_RETURN(sqlite3::Statement * inode_stmt,
                   db.Prepared(kSqlCreateSchemaInode));
  RETURN_IF_ERROR(inode_stmt->Bind(1, root.backing_ino));
  RETURN_IF_ERROR(inode_stmt->Bind(2, root.backing_gen));
  RETURN_IF_ERROR(inode_stmt->Bind(3, root.handle.handle_type));
  std::span<const uint8_t> handle = root.handle.bytes;
  RETURN_IF_ERROR(inode_stmt->Bind(4, handle));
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

// The time in columns `column` (seconds) and the next (nanoseconds) of `row`.
absl::StatusOr<absl::Time> TimeAt(sqlite3::Statement &row, int column) {
  return FromTimespec({.tv_sec = row.Column<int64_t>(column),
                       .tv_nsec = row.Column<int64_t>(column + 1)});
}

struct RootRow {
  // `source` is not the row's; `ctime` only if its attributes are known.
  RootIdentity identity;
  bool dirty = false;
  // cache_state's: of the last start.
  std::optional<std::string> boot_id = std::nullopt;
  std::optional<uint64_t> mount_id = std::nullopt;
};

// The columns of kSqlRootRow; a time takes two.
constexpr int kRootIno = 0;
constexpr int kRootGen = 1;
constexpr int kRootHandleType = 2;
constexpr int kRootHandle = 3;
constexpr int kRootBtime = 4;
constexpr int kRootCtime = 6;
constexpr int kRootDirty = 8;
constexpr int kLastBootId = 9;
constexpr int kLastMountId = 10;

absl::StatusOr<RootRow> ReadRootRow(sqlite3::Connection &db) {
  std::optional<RootRow> root;
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlRootRow));
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
    RootIdentity &found = root.emplace().identity;
    found.backing_ino = row.Column<uint64_t>(kRootIno);
    found.backing_gen = row.Column<uint64_t>(kRootGen);
    ASSIGN_OR_RETURN(found.handle.handle_type,
                     row.ColumnInRange<int>(kRootHandleType));
    found.handle.bytes = row.Column<std::vector<uint8_t>>(kRootHandle);
    if (!row.ColumnIsNull(kRootBtime)) {
      ASSIGN_OR_RETURN(found.btime, TimeAt(row, kRootBtime));
    }
    if (!row.ColumnIsNull(kRootCtime)) {
      ASSIGN_OR_RETURN(found.ctime, TimeAt(row, kRootCtime));
    }
    root->dirty = row.Column<int64_t>(kRootDirty) != 0;
    root->boot_id = row.Column<std::optional<std::string>>(kLastBootId);
    if (!row.ColumnIsNull(kLastMountId)) {
      root->mount_id = row.Column<uint64_t>(kLastMountId);
    }
    return absl::OkStatus();
  }));
  if (!root.has_value()) {
    return FailedPreconditionErrorBuilder()
           << "Corrupt cache: root inode (id 1) is missing";
  }
  return *std::move(root);
}

// The rows to ask SOURCE about, all read before the first is asked about.
absl::StatusOr<std::vector<CachedObject>> RowsToTry(sqlite3::Connection &db) {
  std::vector<CachedObject> objects;
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlRowsToTry));
  RETURN_IF_ERROR(stmt->Bind(1, kMaxRowsToTry));
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
    constexpr int kChangeTime = 3;
    CachedObject &object = objects.emplace_back();
    object.ino = row.Column<uint64_t>(0);
    ASSIGN_OR_RETURN(object.handle.handle_type, row.ColumnInRange<int>(1));
    object.handle.bytes = row.Column<std::vector<uint8_t>>(2);
    ASSIGN_OR_RETURN(object.ctime, TimeAt(row, kChangeTime));
    return absl::OkStatus();
  }));
  return objects;
}

// Whether the cache is known to be SOURCE's: false if it holds nothing to
// compare.
absl::StatusOr<bool> HasProof(sqlite3::Connection &db, const RootRow &stored,
                              const RootIdentity &root,
                              const StartFacts &facts) {
  // Over the last start's mount it is, by construction, whatever the rows say:
  // after an orderly stop all of them may be dirty.
  if (stored.boot_id == facts.boot_id && stored.mount_id == facts.mount_id) {
    return true;
  }
  const std::optional<absl::Time> &root_ctime = stored.identity.ctime;
  if (root_ctime.has_value() && root_ctime == root.ctime) return true;

  // A root row that was dirty may have been outdated by what a crash cut; one
  // that was not has the root's last change time, so another is another's.
  bool shown_another =
      root_ctime.has_value() && root.ctime.has_value() && !stored.dirty;
  ASSIGN_OR_RETURN(std::vector<CachedObject> objects, RowsToTry(db));
  if (!objects.empty()) {
    LOG(INFO) << "SOURCE's root does not show that the cache is this export's: "
                 "asking the server about up to "
              << objects.size() << " objects, each of which may wait for it";
  }
  for (const CachedObject &object : objects) {
    ASSIGN_OR_RETURN(ObjectNow now, facts.look_at(object));
    if (now == ObjectNow::kUnchanged) return true;
    shown_another |= now == ObjectNow::kChanged;
  }
  if (shown_another) {
    return FailedPreconditionErrorBuilder()
           << "Cache database " << DatabaseFile(db)
           << " was created for another NFS server or export than SOURCE: "
              "their roots look the same, but what the cache holds has other "
              "change times there. Give each export an fsid of its own on "
              "every server; "
           << DeleteDatabaseAdvice(DatabaseFile(db));
  }
  if (objects.empty()) return false;
  return FailedPreconditionErrorBuilder()
         << "SOURCE's NFS server says nothing of the " << objects.size()
         << " objects that were asked about of those the cache database "
         << DatabaseFile(db)
         << " holds. It may not be able to yet, as while it starts or before "
            "the exported filesystem is mounted: see that it serves SOURCE, "
            "and start again. Or SOURCE is another server or export than the "
            "cache's: mount the right one, or to use this one "
         << DeleteDatabaseAdvice(DatabaseFile(db));
}

// Refuses a cache that is not `root`'s, or whose stored values are damaged
// (InvalidArgument). Otherwise whether it is known to be `root`'s (HasProof).
absl::StatusOr<bool> CheckCacheIsOfSource(sqlite3::Connection &db,
                                          const RootIdentity &root,
                                          const StartFacts &facts) {
  RETURN_IF_ERROR(CheckStoredValues(db));
  ASSIGN_OR_RETURN(SourceIdentity source, GetSourceIdentity(db));
  if (source != root.source) {
    return FailedPreconditionErrorBuilder()
           << "Cache database " << DatabaseFile(db)
           << " was created for filesystem " << source.ToString()
           << ", but SOURCE is on " << root.source.ToString() << "; "
           << DeleteDatabaseAdvice(DatabaseFile(db));
  }
  ASSIGN_OR_RETURN(RootRow stored, ReadRootRow(db));
  const RootIdentity &was = stored.identity;
  bool same = was.backing_ino == root.backing_ino &&
              (was.backing_gen == 0 || root.backing_gen == 0 ||
               was.backing_gen == root.backing_gen) &&
              BtimesAgree(was.btime, root.btime) && was.handle == root.handle;
  if (!same) {
    auto birth_time = [](std::optional<absl::Time> btime) {
      return btime ? FormatTimeOf(*btime) : std::string("unknown");
    };
    return FailedPreconditionErrorBuilder()
           << "Cache database " << DatabaseFile(db)
           << " was created for a different source directory (inode "
           << was.backing_ino << ", generation " << was.backing_gen
           << ", birth time " << birth_time(was.btime)
           << ") than SOURCE (inode " << root.backing_ino << ", generation "
           << root.backing_gen << ", birth time " << birth_time(root.btime)
           << "), or for an NFS export whose fsid was another; "
           << DeleteDatabaseAdvice(DatabaseFile(db));
  }
  if (root.source.kind == SourceIdentity::Kind::kFsUuid) return true;
  return HasProof(db, stored, root, facts);
}

// Why the existing cache, of the schema `version`, is replaced with a cold one,
// completing "the cache database ..."; empty if it is kept. Whose a cache was
// that is too old to keep does not matter: a cold one only reads the backing
// again. One that is kept is judged as it is, before any step, so that a
// refused one stays as it was: what judges it reads only what every schema
// that is kept has (schema_steps_test, over dcfs/released_schemas).
absl::StatusOr<std::string> JudgeExistingCache(sqlite3::Connection &db,
                                               int64_t version,
                                               const RootIdentity &root,
                                               const StartFacts &facts) {
  if (version < 1 || version > kSchemaVersion) {
    return FailedPreconditionErrorBuilder()
           << "dcfs cache schema version mismatch: found " << version
           << ", this build understands 1 through " << kSchemaVersion
           << "; use the dcfs that wrote it; otherwise "
           << DeleteDatabaseAdvice(DatabaseFile(db));
  }
  std::string why;
  if (!IsKept(version, kSchemaVersion, kSchemaSteps)) {
    why = absl::StrCat("is of an older schema (version ", version,
                       ", this build's is ", kSchemaVersion, ")");
  } else {
    absl::StatusOr<bool> known = CheckCacheIsOfSource(db, root, facts);
    RETURN_IF_ERROR(RefuseDamagedDatabase(DatabaseFile(db), known.status()));
    if (*known) return why;
    why = "holds nothing that shows it to be SOURCE's";
  }
  RETURN_IF_ERROR(facts.may_start_cold(why));
  return why;
}

}  // namespace

std::string DeleteDatabaseAdvice(std::string_view cache_db) {
  return absl::StrCat(kUnmountBeforeDeleting, ", then delete the database ",
                      cache_db, " to start a cold cache");
}

bool SaysDamage(const absl::Status &status) {
  if (absl::StatusOr<int> code = sqlite3::GetSqliteCodeFromStatus(status);
      code.ok()) {
    // SQLITE_ERROR, of statements that never change: "no such table".
    return sqlite3::SaysCorrupt(status) || *code == SQLITE_ERROR;
  }
  return absl::IsFailedPrecondition(status) || absl::IsInvalidArgument(status);
}

absl::Status RefuseDamagedDatabase(std::string_view cache_db,
                                   const absl::Status &status) {
  if (!absl::IsInvalidArgument(status)) return status;
  return FailedPreconditionErrorBuilder()
         << "Cache database " << cache_db
         << " is damaged, or not dcfs's: it holds a value dcfs never writes ("
         << status << "); " << DeleteDatabaseAdvice(cache_db);
}

absl::Status TakeSchemaSteps(sqlite3::Connection &db, int64_t version,
                             std::span<const SchemaStep> steps) {
  if (steps.empty() || steps.back().from < version) return absl::OkStatus();
  LOG(INFO) << "the cache database is of schema version " << version
            << ": taking it to " << steps.back().from + 1;
  return db.Transaction([&]() -> absl::Status {
    for (const SchemaStep &step : steps) {
      if (step.from < version) continue;
      RETURN_IF_ERROR(db.ExecScript(step.sql))
          << "the step from schema version " << step.from;
    }
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                     db.Prepared(kSqlSetSchemaVersion));
    RETURN_IF_ERROR(stmt->Bind(1, steps.back().from + 1));
    return stmt->ExecuteOnce();
  });
}

absl::Status Migrate(sqlite3::Connection &db, const RootIdentity &root,
                     const StartFacts &facts) {
  ASSIGN_OR_RETURN(bool exists, CacheExists(db));
  int64_t version = kSchemaVersion;
  std::string why_cold;
  if (exists) {
    ASSIGN_OR_RETURN(version, ExistingSchemaVersion(db));
    ASSIGN_OR_RETURN(why_cold, JudgeExistingCache(db, version, root, facts));
  }

  // A TRUNCATE checkpoint before anything commits (this transaction, then
  // StartRun's): it restarts the WAL header with new
  // salts even with no frame to copy (sqlite3.c walRestartHdr), and the
  // next commit writes that header. A transaction recomputed from the
  // recovered database may write the very bytes a commit lost to a power
  // loss wrote; under new salts no frame that loss left can chain from it
  // (formal/cachefs_wal.tla, OpenRestart and CrashSound; formal/README.md,
  // "The cache filesystem's WAL"). One daemon owns the database (main.cc's
  // instance lock), so no reader holds the checkpoint back.
  RETURN_IF_ERROR(db.Checkpoint())
      << "the start's checkpoint of the cache database";
  if (exists && why_cold.empty()) {
    return TakeSchemaSteps(db, version, kSchemaSteps);
  }
  return db.Transaction([&]() -> absl::Status {
    if (exists) {
      LOG(WARNING) << "the cache database " << why_cold
                   << ": starting a cold cache in its place";
      RETURN_IF_ERROR(DropAllTables(db));
    }
    return CreateSchema(db, root);
  });
}

absl::StatusOr<int64_t> GetSchemaVersion(sqlite3::Connection &db) {
  return ReadCacheState<int64_t>(
      db, kSqlGetSchemaVersion,
      [](sqlite3::Statement &row) { return row.Column<int64_t>(0); });
}

absl::StatusOr<SourceIdentity> GetSourceIdentity(sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(std::string bytes,
                   ReadCacheState<std::string>(
                       db, kSqlGetSourceIdentity, [](sqlite3::Statement &row) {
                         std::vector<uint8_t> blob =
                             row.Column<std::vector<uint8_t>>(0);
                         return std::string(blob.begin(), blob.end());
                       }));
  return SourceIdentity::Parse(bytes);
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
  // Pinned: MountIdFactsTest.EachMountOfTheDeviceHasANewLargerId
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

absl::StatusOr<std::optional<std::string>> GetSourceIdMap(
    sqlite3::Connection &db) {
  return ReadCacheState<std::optional<std::string>>(
      db, kSqlGetSourceIdMap, [](sqlite3::Statement &row) {
        return row.Column<std::optional<std::string>>(0);
      });
}

absl::Status SetSourceIdMap(sqlite3::Connection &db, std::string_view id_map) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlSetSourceIdMap));
  RETURN_IF_ERROR(stmt->Bind(1, id_map));
  RETURN_IF_ERROR(stmt->ExecuteOnce());
  RET_CHECK_EQ(db.Changes(), 1) << "the cache_state row is missing";
  return absl::OkStatus();
}

absl::Status ForgetSourceIdMap(sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   db.Prepared(kSqlForgetSourceIdMap));
  RETURN_IF_ERROR(stmt->ExecuteOnce());
  RET_CHECK_EQ(db.Changes(), 1) << "the cache_state row is missing";
  return absl::OkStatus();
}

absl::StatusOr<std::string> GetClosedMountpoints(sqlite3::Connection &db) {
  return ReadCacheState<std::string>(
      db, kSqlGetClosedMountpoints,
      [](sqlite3::Statement &row) { return row.Column<std::string>(0); });
}

absl::Status SetClosedMountpoints(sqlite3::Connection &db,
                                  std::string_view names) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   db.Prepared(kSqlSetClosedMountpoints));
  RETURN_IF_ERROR(stmt->Bind(1, names));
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
