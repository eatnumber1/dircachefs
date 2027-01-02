// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/migrate.h"

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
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
#include "bedrock/sqlite.h"
#include "bedrock/sqlite_rewrite_wal.h"
#include "bedrock/status.h"
#include "dcfs/cache_mark.h"
#include "dcfs/device_id.h"
#include "dcfs/file_handle.h"
#include "dcfs/handle_identity.h"
#include "dcfs/schema.h"
#include "dcfs/sql_statements.h"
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
// The statement is not kept (Connection::Prepared): a start alone reads the
// row, and a kept one takes of the memory that SQLite sets aside for what a
// request allocates (sqlite3.c:sqlite3DbMallocRawNN).
template <typename T, typename Read>
absl::StatusOr<T> ReadCacheState(sqlite3::Connection &db, std::string_view sql,
                                 Read read_row) {
  ASSIGN_OR_RETURN(sqlite3::Statement stmt,
                   sqlite3::Statement::Prepare(db, sql));
  ASSIGN_OR_RETURN(bool has_row, stmt.Step());
  if (has_row) return read_row(stmt);
  return FailedPreconditionErrorBuilder()
         << "Corrupt cache: the cache_state row is missing";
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

// Drops every table of `db` but kTablesOfNotes, which refer to no other, and
// with them their indexes and triggers: an older schema's, so that CreateSchema
// can start afresh in the same transaction. Their rows reference one another
// (foreign keys, some in a cycle), so the checks wait for the commit
// (defer_foreign_keys), by which no table, and so no row, is left to violate
// one.
absl::Status DropAllTables(sqlite3::Connection &db) {
  RETURN_IF_ERROR(db.ExecScript("PRAGMA defer_foreign_keys = ON"));
  std::vector<std::string> tables;
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlListTables));
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
    std::string table = row.Column<std::string>(0);
    if (!absl::c_linear_search(kTablesOfNotes, table)) {
      tables.push_back(std::move(table));
    }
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

// The rows to ask SOURCE about, all read before the first is asked about: those
// whose attributes are known, or those whose are not.
absl::StatusOr<std::vector<CachedObject>> RowsToTry(sqlite3::Connection &db,
                                                    bool known) {
  std::vector<CachedObject> objects;
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlRowsToTry));
  RETURN_IF_ERROR(stmt->BindAll(int64_t{known}, kMaxRowsToTry));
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

// Whether the cache is known to be SOURCE's: false if nothing that it holds
// tells.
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
  ASSIGN_OR_RETURN(std::vector<CachedObject> objects,
                   RowsToTry(db, /*known=*/true));
  // A start may have made every row unknown (ForgetEveryOwner). One whose
  // object is unchanged is proof all the same; one whose object is not may be
  // unknown for that, so it is no sign of another source.
  bool known = !objects.empty();
  if (!known) {
    ASSIGN_OR_RETURN(objects, RowsToTry(db, /*known=*/false));
  }
  bool silent = false;
  if (!objects.empty()) {
    LOG(INFO) << "SOURCE's root does not show that the cache is this export's: "
                 "asking the server about up to "
              << objects.size() << " objects, each of which may wait for it";
  }
  for (const CachedObject &object : objects) {
    ASSIGN_OR_RETURN(ObjectNow now, facts.look_at(object));
    if (now == ObjectNow::kUnchanged) return true;
    shown_another |= known && now == ObjectNow::kChanged;
    silent |= now == ObjectNow::kNoAnswer;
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
  if (!silent) return false;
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

}  // namespace

absl::Status CheckStoredRootAndValues(sqlite3::Connection &db) {
  RETURN_IF_ERROR(CheckStoredValues(db));
  return ReadRootRow(db).status();
}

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

namespace {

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

// The first column of the first row that `stmt` answers, if it has one.
template <typename T>
absl::StatusOr<std::optional<T>> FirstValue(sqlite3::Statement &stmt) {
  absl::StatusOr<std::optional<T>> value =
      [&]() -> absl::StatusOr<std::optional<T>> {
    ASSIGN_OR_RETURN(bool has_row, stmt.Step());
    if (!has_row) return std::nullopt;
    return stmt.Column<std::optional<T>>(0);
  }();
  absl::Status reset = stmt.Reset();
  if (!reset.ok()) return reset;
  return value;
}

// The number that `sql`, a query of one, answers.
absl::StatusOr<int64_t> NumberIn(sqlite3::Connection &db,
                                 std::string_view sql) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(sql));
  ASSIGN_OR_RETURN(std::optional<int64_t> number, FirstValue<int64_t>(*stmt));
  RET_CHECK(number.has_value()) << sql;
  return *number;
}

// The SQL function handle_generation(handle_type, handle).
template <HandleFormat kFormat>
void HandleGeneration(sqlite3_context *absl_nonnull context, int argc,
                      sqlite3_value *absl_nonnull *absl_nonnull argv) {
  std::span<sqlite3_value *absl_nonnull> args =
      SpanOf(argv, static_cast<size_t>(argc));
  // (The blob before its size: https://sqlite.org/c3ref/value_blob.html.)
  const auto *blob = static_cast<const uint8_t *>(sqlite3_value_blob(args[1]));
  std::span<const uint8_t> bytes =
      SpanOf(blob, static_cast<size_t>(sqlite3_value_bytes(args[1])));
  FileHandle handle{.handle_type = sqlite3_value_int(args[0]),
                    .bytes = {bytes.begin(), bytes.end()}};
  absl::StatusOr<HandleIdentity> identity = ReadHandle(kFormat, handle);
  if (identity.ok()) {
    sqlite3_result_int64(context, int64_t{identity->generation});
    return;
  }
  std::string why = absl::StrCat(identity.status());
  sqlite3_result_error(context, why.data(), static_cast<int>(why.size()));
}

template <HandleFormat kFormat>
absl::Status DefineHandleGenerationOf(sqlite3::Connection &db) {
  RET_CHECK_EQ(sqlite3_create_function_v2(
                   db.Get(), "handle_generation", /*nArg=*/2,
                   SQLITE_UTF8 | SQLITE_DETERMINISTIC, /*pApp=*/nullptr,
                   &HandleGeneration<kFormat>, /*xStep=*/nullptr,
                   /*xFinal=*/nullptr, /*xDestroy=*/nullptr),
               SQLITE_OK);
  return absl::OkStatus();
}

absl::Status DefineHandleGeneration(sqlite3::Connection &db,
                                    HandleFormat format) {
  switch (format) {
    case HandleFormat::kExt4:
      return DefineHandleGenerationOf<HandleFormat::kExt4>(db);
    case HandleFormat::kXfs:
      return DefineHandleGenerationOf<HandleFormat::kXfs>(db);
    case HandleFormat::kBtrfs:
      return DefineHandleGenerationOf<HandleFormat::kBtrfs>(db);
  }
}

// Whether every row refers to one that is there, which SQLite does not see to
// while foreign keys are off.
absl::Status CheckForeignKeys(sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   db.Prepared("PRAGMA foreign_key_check"));
  ASSIGN_OR_RETURN(std::optional<std::string> table,
                   FirstValue<std::string>(*stmt));
  if (!table.has_value()) return absl::OkStatus();
  return FailedPreconditionErrorBuilder()
         << "Cache database " << DatabaseFile(db) << " is damaged: a row of "
         << *table << " names a row that is not there; "
         << DeleteDatabaseAdvice(DatabaseFile(db));
}

// Runs `convert`, a transaction, with foreign keys off, which SQLite would
// check at each of its rows, and with a page cache of 256 MiB, both as they
// were after it.
// chosen: a million files take 1.1 GB of writes with it and 3.7 GB with the
// default's 2 MB, and 43 s where they took 469 s (phase 14's design, section
// 6).
absl::Status ForConversion(sqlite3::Connection &db,
                           absl::FunctionRef<absl::Status()> convert) {
  ASSIGN_OR_RETURN(int64_t cache_size, NumberIn(db, "PRAGMA cache_size"));
  RETURN_IF_ERROR(db.Exec("PRAGMA cache_size = -262144"));
  // (No error inside a transaction, where it does nothing; so it is read back.)
  RETURN_IF_ERROR(db.Exec("PRAGMA foreign_keys = OFF"));
  ASSIGN_OR_RETURN(int64_t still_on, NumberIn(db, "PRAGMA foreign_keys"));
  RET_CHECK_EQ(still_on, 0);
  absl::Status status = convert();
  status.Update(db.Exec("PRAGMA foreign_keys = ON"));
  absl::StatusOr<int64_t> on = NumberIn(db, "PRAGMA foreign_keys");
  status.Update(on.status());
  if (status.ok()) RET_CHECK_EQ(*on, 1);
  status.Update(db.Exec(absl::StrCat("PRAGMA cache_size = ", cache_size)));
  return status;
}

bool SaysDiskFull(const absl::Status &status) {
  absl::StatusOr<int> code = sqlite3::GetSqliteCodeFromStatus(status);
  return code.ok() && *code == SQLITE_FULL;
}

// The refusal of `cache_db` for `status`, what is wrong with its rows.
absl::Status DamagedDatabaseError(std::string_view cache_db,
                                  const absl::Status &status) {
  return FailedPreconditionErrorBuilder()
         << "Cache database " << cache_db
         << " is damaged, or not dcfs's: it holds a value dcfs never writes ("
         << status << "); " << DeleteDatabaseAdvice(cache_db);
}

// Whether `status`, of a conversion, says that a row is none that dcfs wrote:
// two rows with one inode number (SQLITE_CONSTRAINT), a row of an inode that
// has none (SQLITE_MISMATCH: a key that would be NULL), or a handle that is not
// one of the filesystem's (SQLITE_ERROR, from handle_generation).
bool SaysRowsCannotBeConverted(const absl::Status &status) {
  constexpr int kPrimaryCode = 0xff;  // https://sqlite.org/rescode.html
  absl::StatusOr<int> code = sqlite3::GetSqliteCodeFromStatus(status);
  return code.ok() && ((*code & kPrimaryCode) == SQLITE_CONSTRAINT ||
                       *code == SQLITE_MISMATCH || *code == SQLITE_ERROR);
}

// How many times its size a conversion needs of free space: the write-ahead
// log holds the whole new database, 1.3 times the old one, before the file
// itself grows by the 0.3 (phase 14's design, section 6).
constexpr int64_t kRoomForConversion = 2;

// How many rows one statement of a conversion changes.
// chosen: until a statement ends, SQLite keeps in memory the rows whose key it
// changes and the pages as they were: 0.4 GiB for three million files with
// this, and 0.9 GiB with one statement for a table.
constexpr int64_t kRowsAtOnce = 10'000;

absl::Status Renumber(sqlite3::Connection &db, const SqlRenumber &renumber) {
  constexpr auto kBase = static_cast<int64_t>(kDerivedNodeidBase);
  // The rows in the order of their keys. A nodeid may be the key: a row that
  // has its new one comes after all that are to get theirs.
  ASSIGN_OR_RETURN(
      sqlite3::Statement * next,
      db.Prepared(absl::StrCat(
          "SELECT max(row) FROM (SELECT rowid AS row FROM ", renumber.table,
          " WHERE rowid > ?1 AND rowid < ?2 "
          "ORDER BY rowid LIMIT ?3)")));
  ASSIGN_OR_RETURN(
      sqlite3::Statement * update,
      db.Prepared(absl::StrCat("UPDATE ", renumber.table, " SET ", renumber.set,
                               " WHERE rowid > ?2 AND rowid <= ?3 AND NOT (",
                               renumber.but, ")")));
  int64_t done = 0;
  while (true) {
    RETURN_IF_ERROR(next->BindAll(done, kBase, kRowsAtOnce));
    ASSIGN_OR_RETURN(std::optional<int64_t> last, FirstValue<int64_t>(*next));
    if (!last.has_value()) return absl::OkStatus();
    RETURN_IF_ERROR(update->BindAll(kBase, done, *last));
    RETURN_IF_ERROR(update->ExecuteOnce());
    done = *last;
  }
}

absl::Status GiveDerivedNodeids(sqlite3::Connection &db, HandleFormat format) {
  ASSIGN_OR_RETURN(int64_t files, NumberIn(db, kSqlCountInodes));
  LOG(INFO)
      << "giving " << files
      << " cached files the nodeids that NFS clients keep if the cache is "
         "deleted: once, a minute or so for each few million";
  RETURN_IF_ERROR(DefineHandleGeneration(db, format));
  for (const SqlRenumber &renumber : kSqlGiveDerivedNodeids) {
    RETURN_IF_ERROR(Renumber(db, renumber));
  }
  return absl::OkStatus();
}

absl::Status TakeStep(sqlite3::Connection &db, const SchemaStep &step,
                      std::optional<HandleFormat> format) {
  RETURN_IF_ERROR(db.ExecScript(step.sql))
      << "the step from schema version " << step.from;
  if (!step.gives_derived_nodeids || !format.has_value()) {
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(GiveDerivedNodeids(db, *format))
      << "the conversion from schema version " << step.from;
  return absl::OkStatus();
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
  return DamagedDatabaseError(cache_db, status);
}

absl::Status TakeSchemaSteps(sqlite3::Connection &db, int64_t version,
                             std::span<const SchemaStep> steps,
                             std::optional<HandleFormat> format) {
  if (steps.empty() || steps.back().from < version) return absl::OkStatus();
  LOG(INFO) << "the cache database is of schema version " << version
            << ": taking it to " << steps.back().from + 1;
  // The steps still to take.
  steps = steps.subspan(static_cast<size_t>(absl::c_count_if(
      steps, [&](const SchemaStep &step) { return step.from < version; })));
  bool converts =
      format.has_value() && absl::c_any_of(steps, [](const SchemaStep &step) {
        return step.gives_derived_nodeids;
      });
  auto take = [&] {
    return db.Transaction([&]() -> absl::Status {
      for (const SchemaStep &step : steps) {
        RETURN_IF_ERROR(TakeStep(db, step, format));
      }
      if (converts) RETURN_IF_ERROR(CheckForeignKeys(db));
      ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                       db.Prepared(kSqlSetSchemaVersion));
      RETURN_IF_ERROR(stmt->Bind(1, steps.back().from + 1));
      return stmt->ExecuteOnce();
    });
  };
  if (!converts) return take();
  ASSIGN_OR_RETURN(int64_t bytes, NumberIn(db, kSqlDatabaseBytes));
  absl::Status taken = ForConversion(db, take);
  if (SaysRowsCannotBeConverted(taken)) {
    return DamagedDatabaseError(DatabaseFile(db), taken);
  }
  if (!SaysDiskFull(taken)) return taken;
  constexpr int64_t kMebibyte = 1 << 20;
  return absl::StatusBuilder(taken)
         << "the update of the cache database " << DatabaseFile(db)
         << " to this version of dcfs, which writes it anew, needs about "
         << (kRoomForConversion * bytes / kMebibyte) + 1
         << " MiB free on its filesystem; the cache is as it was, and the "
            "dcfs that wrote it can still use it";
}

namespace {

// Opens `database`; Unavailable, and says so, if another program has it open.
absl::StatusOr<sqlite3::Connection> OpenAlone(
    const sqlite3::ConnectionFactory &database) {
  absl::StatusOr<sqlite3::Connection> opened = database.Open();
  absl::StatusOr<int> code = sqlite3::GetSqliteCodeFromStatus(opened.status());
  if (!code.ok() || *code != SQLITE_BUSY) return opened;
  return absl::StatusBuilder(opened.status())
         << "another program, such as sqlite3, has the cache database "
         << database.path << " open; end it there, and try again";
}

}  // namespace

absl::StatusOr<sqlite3::Connection> OpenCacheDatabase(std::string path) {
  sqlite3::ConnectionFactory database = {.path = std::move(path),
                                         .only_user = true};
  {
    // Nothing is taken from the log before its disk has it (formal/README.md,
    // "A sync that fails"). This connection keeps every other program out while
    // the log is written over, and what it read of the log goes with it.
    ASSIGN_OR_RETURN(sqlite3::Connection alone, OpenAlone(database));
    RETURN_IF_ERROR(alone.LeaveWalAsFound());
    RETURN_IF_ERROR(bedrock::RewriteWal(database.path))
        << "the log of the cache database " << database.path
        << " cannot be written to its disk. The cache is as it was, and this "
           "may be tried again";
  }
  return OpenAlone(database);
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
  // Before the commit that says there is one: the other way round, a crash
  // between the two would leave a cache that seems to have lost its mark
  // (formal/known_bugs/full_cache_version_first). (A cold cache in the place of
  // one that has lost it goes on without: made now, the mark would vouch for
  // the old one if a crash left that.)
  if (facts.mark != nullptr && (!exists || version < kFirstWithMark)) {
    RETURN_IF_ERROR(facts.mark->Make());
  }
  if (exists && why_cold.empty()) {
    return TakeSchemaSteps(db, version, kSchemaSteps, facts.handle_format);
  }
  return db.Transaction([&]() -> absl::Status {
    if (exists) {
      LOG(WARNING) << "the cache database " << why_cold
                   << ": starting a cold cache in its place";
      // The NFS server may still make the change that a killed run was waiting
      // for (HiddenFiles::IsLate), and the rows that say which it was go now.
      if (version >= kFirstWithNotes) {
        RETURN_IF_ERROR(db.Exec(kSqlNoteLastRunsChanges));
      }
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

absl::StatusOr<bool> GetMadeOnBoot(sqlite3::Connection &db) {
  return ReadCacheState<bool>(
      db, kSqlGetMadeOnBoot,
      [](sqlite3::Statement &row) { return !row.ColumnIsNull(0); });
}

absl::Status SetMadeOnBoot(sqlite3::Connection &db,
                           std::optional<std::string_view> made_on) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlSetMadeOnBoot));
  RETURN_IF_ERROR(stmt->Bind(1, made_on));
  RETURN_IF_ERROR(stmt->ExecuteOnce());
  RET_CHECK_EQ(db.Changes(), 1) << "the cache_state row is missing";
  return absl::OkStatus();
}

absl::StatusOr<bool> GetUnnamedRows(sqlite3::Connection &db) {
  return ReadCacheState<bool>(
      db, kSqlGetUnnamedRows,
      [](sqlite3::Statement &row) { return row.Column<int64_t>(0) != 0; });
}

absl::Status SetUnnamedRows(sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlSetUnnamedRows));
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

absl::StatusOr<bool> HasMountsOrNotes(sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(int64_t records, NumberIn(db, kSqlFsckOnlyRecords));
  return records != 0;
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
