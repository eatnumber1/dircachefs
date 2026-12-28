// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/sqlite.h"

#include <bit>
#include <cerrno>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/cord.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "dcfs/protocol_events.h"
#include "sqlite3.h"

namespace dcfs::sqlite3 {

namespace {

// The bits of a sqlite3 extended result code that are its primary result code:
// the low byte (https://www.sqlite.org/rescode.html, "Primary Result Codes
// versus Extended Result Codes").
constexpr int kPrimaryCodeBits = 0xFF;

// Whether a (nonzero) sqlite3 extended result code is a failure of the cache
// database's own storage: its disk, its filesystem gone read-only after an
// aborted journal (SQLITE_READONLY), or a read its filesystem refused, which
// SQLite reports as a corrupt database (unixRead returns a pread's EIO as
// SQLITE_IOERR_CORRUPTFS, which sqlite3VdbeExec turns into SQLITE_CORRUPT;
// SQLite 3.53.4). A database that is corrupt cannot be told from that, so it
// is one too.
constexpr bool StorageFailed(int extended_code) {
  switch (extended_code & kPrimaryCodeBits) {
    case SQLITE_IOERR:
    case SQLITE_READONLY:
    case SQLITE_CORRUPT:
      return true;
    default:
      return false;
  }
}

// Builds the Status for a (nonzero) sqlite3 extended result code, with
// `message` (typically from sqlite3_errmsg) as the Status's message and the
// extended code attached as a payload (see GetSqliteCodeFromStatus).
absl::Status MakeSqliteStatus(int extended_code, std::string_view message) {
  absl::Status status(Sqlite3ErrorCodeToCanonical(extended_code), message);
  status.SetPayload(kSqliteTypeUrl, absl::Cord(absl::StrCat(extended_code)));
  // A failure of the cache database's own storage is EIO to the kernel, not
  // what the code table gives UNAVAILABLE (EAGAIN: retry), which is right
  // for BUSY and LOCKED only, or INTERNAL (ELIBBAD) for CORRUPT. The status
  // keeps its code (callers that retry on UNAVAILABLE still see it); the
  // errno payload is what StatusToErrno reads first (docs/style.md 1.6, item
  // 1).
  if (StorageFailed(extended_code)) {
    status.SetPayload(kErrnoTypeUrl, absl::Cord(ErrnoToErrorName(EIO)));
    // dcfs's own cache, not the backing filesystem: dcfs produced this EIO
    // (ProducedByDcfs), so the request's handler logs it at ERROR.
    status.SetPayload(kOriginTypeUrl, absl::Cord("dcfs"));
  }
  // Not a full disk's ENOSPC, RESOURCE_EXHAUSTED's own.
  if ((extended_code & kPrimaryCodeBits) == SQLITE_NOMEM) {
    status.SetPayload(kErrnoTypeUrl, absl::Cord(ErrnoToErrorName(ENOMEM)));
  }
  return status;
}

// SQLITE_TRANSIENT: sqlite3.h defines it as a C-style cast of -1 to the
// destructor type, the value that tells sqlite3_bind_text64 and
// sqlite3_bind_blob64 to copy the bytes before they return.
sqlite3_destructor_type Transient() {
  return std::bit_cast<sqlite3_destructor_type>(intptr_t{-1});
}

}  // namespace

absl::StatusCode Sqlite3ErrorCodeToCanonical(int err) {
  // With SQLITE_OPEN_EXRESCODE (always set by ConnectionFactory::Open), `err`
  // may be an extended result code.
  switch (err & kPrimaryCodeBits) {
    case SQLITE_OK:
    case SQLITE_ROW:
    case SQLITE_DONE:
      return absl::StatusCode::kOk;
    case SQLITE_BUSY:
    case SQLITE_LOCKED:
      return absl::StatusCode::kUnavailable;
    case SQLITE_NOTFOUND:
      return absl::StatusCode::kNotFound;
    case SQLITE_MISUSE:
      return absl::StatusCode::kInternal;
    case SQLITE_RANGE:
    case SQLITE_MISMATCH:
      return absl::StatusCode::kInvalidArgument;
    case SQLITE_FULL:
    case SQLITE_NOMEM:
      return absl::StatusCode::kResourceExhausted;
    case SQLITE_CANTOPEN:
    case SQLITE_IOERR:
    case SQLITE_READONLY:
      return absl::StatusCode::kUnavailable;
    case SQLITE_CONSTRAINT:
      switch (err) {
        case SQLITE_CONSTRAINT_UNIQUE:
        case SQLITE_CONSTRAINT_PRIMARYKEY:
          return absl::StatusCode::kAlreadyExists;
        default:
          return absl::StatusCode::kFailedPrecondition;
      }
    default:
      return absl::StatusCode::kInternal;
  }
}

absl::Status Sqlite3ErrorCodeToStatus(int err) {
  if (err == SQLITE_OK) return absl::OkStatus();
  return MakeSqliteStatus(err, sqlite3_errstr(err));
}

absl::StatusOr<int> GetSqliteCodeFromStatus(const absl::Status &status) {
  std::optional<absl::Cord> payload = status.GetPayload(kSqliteTypeUrl);
  if (!payload) {
    return NotFoundErrorBuilder()
           << "Cannot get sqlite code from Status: no payload in Status: "
           << status;
  }
  int code = 0;
  if (!absl::SimpleAtoi(std::string(*payload), &code)) {
    return InternalErrorBuilder()
           << "Malformed sqlite status payload: " << *payload;
  }
  return code;
}

bool IsStorageFailure(const absl::Status &status) {
  absl::StatusOr<int> code = GetSqliteCodeFromStatus(status);
  return code.ok() && StorageFailed(*code);
}

bool SaysCorrupt(const absl::Status &status) {
  absl::StatusOr<int> code = GetSqliteCodeFromStatus(status);
  return code.ok() && ((*code & kPrimaryCodeBits) == SQLITE_CORRUPT ||
                       (*code & kPrimaryCodeBits) == SQLITE_NOTADB);
}

bool SaysLocked(const absl::Status &status) {
  absl::StatusOr<int> code = GetSqliteCodeFromStatus(status);
  return code.ok() && ((*code & kPrimaryCodeBits) == SQLITE_BUSY ||
                       (*code & kPrimaryCodeBits) == SQLITE_LOCKED);
}

namespace {

// SQLite's error log (SQLITE_CONFIG_LOG) while an OutOfMemoryWatch lives.
void NoteOutOfMemory(void *absl_nonnull ran_out, int code,
                     const char *absl_nullable /*message*/) {
  if ((code & kPrimaryCodeBits) == SQLITE_NOMEM) {
    *static_cast<bool *>(ran_out) = true;
  }
}

}  // namespace

// (The log may be set at any time: sqlite3_config, mAnytimeConfigOption.)
OutOfMemoryWatch::OutOfMemoryWatch()
    : ran_out_(sqlite3_config(SQLITE_CONFIG_LOG, &NoteOutOfMemory,
                              static_cast<void *>(&ran_out_)) != SQLITE_OK) {}

OutOfMemoryWatch::~OutOfMemoryWatch() {
  sqlite3_config(SQLITE_CONFIG_LOG, nullptr, nullptr);
}

// --- Statement --------------------------------------------------------

Statement::Statement(sqlite3_stmt &stmt,
                     ProtocolEvents *absl_nullable const &observer)
    : stmt_(&stmt), observer_(&observer) {}

Statement::Statement(Statement &&o) noexcept : Statement() {
  *this = std::move(o);
}

Statement &Statement::operator=(Statement &&o) noexcept {
  using std::swap;
  swap(stmt_, o.stmt_);
  swap(has_secret_, o.has_secret_);
  swap(observer_, o.observer_);
  return *this;
}

Statement::~Statement() {
  if (stmt_ == nullptr) return;
  // sqlite3_finalize's return code just mirrors the error (if any) of the
  // statement's last Step(), which was already surfaced to the caller from
  // Step() itself; nothing new to report here, and destructors can't return
  // errors anyway.
  sqlite3_finalize(stmt_);
}

absl::StatusOr<Statement> Statement::Prepare(Connection &db,
                                             std::string_view sql,
                                             unsigned int flags) {
  sqlite3_stmt *stmt = nullptr;
  const char *tail = nullptr;
  int rc = sqlite3_prepare_v3(
      db.Get(), sql.data(), static_cast<int>(sql.size()), flags, &stmt, &tail);
  if (rc != SQLITE_OK) {
    return absl::StatusBuilder(db.LastErrorStatus())
           << "while preparing SQL: " << sql;
  }
  RET_CHECK_NE(stmt, nullptr);
  if (tail != std::to_address(sql.end())) {
    // Statement::Prepare only prepares a single SQL statement.
    sqlite3_finalize(stmt);
    return InvalidArgumentErrorBuilder()
           << "Extra SQL text after first statement: " << tail;
  }
  return Statement(*stmt, db.observer());
}

absl::Status Statement::StatusFromRc(int rc) const {
  if (rc == SQLITE_OK) return absl::OkStatus();
  ::sqlite3 *db = sqlite3_db_handle(stmt_);
  if (db == nullptr) return Sqlite3ErrorCodeToStatus(rc);
  int code = sqlite3_extended_errcode(db);
  return MakeSqliteStatus(code, sqlite3_errmsg(db));
}

absl::Status Statement::Reset() { return StatusFromRc(sqlite3_reset(stmt_)); }

absl::Status Statement::ClearBindings() {
  return StatusFromRc(sqlite3_clear_bindings(stmt_));
}

absl::Status Statement::Bind(int index, int64_t value) {
  return StatusFromRc(sqlite3_bind_int64(stmt_, index, value));
}

absl::Status Statement::Bind(int index, int value) {
  return Bind(index, static_cast<int64_t>(value));
}

absl::Status Statement::Bind(int index, uint64_t value) {
  return Bind(index, std::bit_cast<int64_t>(value));
}

absl::Status Statement::Bind(int index, double value) {
  return StatusFromRc(sqlite3_bind_double(stmt_, index, value));
}

absl::Status Statement::Bind(int index, bool value) {
  return Bind(index, value ? int64_t{1} : int64_t{0});
}

absl::Status Statement::Bind(int index, std::string_view value) {
  // A NULL third argument to sqlite3_bind_text64 binds SQL NULL regardless
  // of length, so route empty (but non-NULL) values through a valid,
  // never-dereferenced (length 0) pointer to bind an empty string instead.
  static constexpr char kEmpty = '\0';
  const char *ptr = value.empty() ? &kEmpty : value.data();
  return StatusFromRc(sqlite3_bind_text64(stmt_, index, ptr, value.size(),
                                          Transient(), SQLITE_UTF8));
}

absl::Status Statement::Bind(int index, std::span<const uint8_t> value) {
  // See Bind(string_view) above -- same NULL-pointer-means-NULL hazard.
  static constexpr uint8_t kEmpty = 0;
  const void *ptr =
      value.empty() ? static_cast<const void *>(&kEmpty) : value.data();
  return StatusFromRc(
      sqlite3_bind_blob64(stmt_, index, ptr, value.size(), Transient()));
}

absl::Status Statement::BindSecret(int index, std::span<const uint8_t> value) {
  has_secret_ = true;
  return Bind(index, value);
}

absl::Status Statement::Bind(int index, std::nullopt_t) { return Null(index); }

absl::Status Statement::Null(int index) {
  return StatusFromRc(sqlite3_bind_null(stmt_, index));
}

absl::Status Statement::OutOfRange(int index, int64_t value) const {
  return InvalidArgumentErrorBuilder()
         << "column "
         // NULL if SQLite ran out of memory.
         << absl::NullSafeStringView(sqlite3_column_name(stmt_, index)) << ": "
         << value << " is out of range";
}

bool Statement::ColumnIsNull(int index) {
  return sqlite3_column_type(stmt_, index) == SQLITE_NULL;
}

absl::StatusOr<bool> Statement::Step() {
  VLOG(3) << "sqlite3_step: "
          << (has_secret_ ? std::string(Sql()) : ExpandedSql());
  if (ProtocolEvents *observer = *observer_) {
    observer->SqliteStep(Sql());
  }
  int rc = sqlite3_step(stmt_);
  VLOG(3) << "sqlite3_step: -> "
          << (rc == SQLITE_ROW    ? "row"
              : rc == SQLITE_DONE ? "done"
                                  : sqlite3_errstr(rc));
  if (rc == SQLITE_ROW) return true;
  if (rc == SQLITE_DONE) return false;
  return StatusFromRc(rc);
}

absl::Status Statement::ForEachRow(
    absl::FunctionRef<absl::Status(Statement &)> fn) {
  absl::Cleanup reset_when_done = [this] { Reset().IgnoreError(); };
  while (true) {
    ASSIGN_OR_RETURN(bool has_row, Step());
    if (!has_row) return absl::OkStatus();
    RETURN_IF_ERROR(fn(*this));
  }
}

absl::Status Statement::ExecuteOnce() {
  absl::Cleanup reset_when_done = [this] { Reset().IgnoreError(); };
  ASSIGN_OR_RETURN(bool has_row, Step());
  RET_CHECK(!has_row)
      << "ExecuteOnce: statement produced a row (expected none): " << Sql();
  return absl::OkStatus();
}

std::string_view Statement::Sql() const {
  const char *sql = sqlite3_sql(stmt_);
  return sql != nullptr ? std::string_view(sql) : std::string_view();
}

std::string Statement::ExpandedSql() const {
  char *sql = sqlite3_expanded_sql(stmt_);
  if (sql == nullptr) return {};
  absl::Cleanup free_sql([sql] { sqlite3_free(sql); });
  return {sql};
}

sqlite3_stmt *Statement::Get() const { return stmt_; }

// --- Connection ---------------------------------------------------------

// The wal hook's state (CheckpointAfterCommit's argument).
struct WalState {
  // The WAL size, in frames, from which a commit is followed by a
  // checkpoint: SQLite's own autocheckpoint's, read at the open.
  int autocheckpoint_frames = 0;
  // A failure of the cache's storage in an fsync of the WAL (or a
  // checkpoint's of the database file), which every later MakeDurable()
  // returns; OK while there is none.
  absl::Status failure = absl::OkStatus();
};

// Out of line: WalState is complete only here.
Connection::Connection() = default;

Connection::Connection(::sqlite3 &db) : db_(&db) {}

Connection::Connection(Connection &&o) noexcept : Connection() {
  *this = std::move(o);
}

Connection &Connection::operator=(Connection &&o) noexcept {
  using std::swap;
  swap(db_, o.db_);
  swap(observer_, o.observer_);
  swap(statement_cache_, o.statement_cache_);
  swap(savepoint_depth_, o.savepoint_depth_);
  swap(sync_transaction_, o.sync_transaction_);
  swap(undo_failed_, o.undo_failed_);
  swap(durable_version_, o.durable_version_);
  swap(wal_, o.wal_);
  return *this;
}

Connection::~Connection() { Close().IgnoreError(); }

::sqlite3 *Connection::Get() const { return db_; }

absl::Status Connection::LastErrorStatus() const {
  int code = sqlite3_extended_errcode(db_);
  return MakeSqliteStatus(code, sqlite3_errmsg(db_));
}

absl::Status Connection::Close() {
  if (db_ == nullptr) return absl::OkStatus();
  if (!StorageFailure().ok()) {
    // SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE takes an int (1: on) and an int* to
    // report the setting (null: not wanted); sqlite3_db_config fails only
    // for an op it does not know.
    RET_CHECK_EQ(sqlite3_db_config(db_, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1,
                                   static_cast<int *>(nullptr)),
                 SQLITE_OK);
  }
  // Finalize every statement we cached before closing, so sqlite3_close
  // doesn't fail with SQLITE_BUSY because of our own outstanding statements.
  statement_cache_.clear();
  int rc = sqlite3_close(db_);
  if (rc != SQLITE_OK) {
    // The handle is still open and usable when sqlite3_close fails (e.g.
    // something outside our own cache -- a backup object, say -- still
    // references it); leave db_ set so a retried Close() can try again
    // rather than silently leaking it.
    return LastErrorStatus();
  }
  db_ = nullptr;
  *observer_ = nullptr;
  return absl::OkStatus();
}

absl::Status Connection::Checkpoint() {
  if (sqlite3_wal_checkpoint_v2(db_, /*zDb=*/nullptr,
                                SQLITE_CHECKPOINT_TRUNCATE,
                                /*pnLog=*/nullptr,
                                /*pnCkpt=*/nullptr) != SQLITE_OK) {
    absl::Status failed = LastErrorStatus();
    // Its fsync of the WAL, or of the database file, failed: no later fsync
    // can tell whether the pages reached the disk (MakeDurable).
    if (IsStorageFailure(failed)) wal_->failure = failed;
    return failed;
  }
  // LeaveWalAsFound's end: what the WAL holds now is this connection's.
  sqlite3_db_config(db_, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 0,
                    static_cast<int *>(nullptr));
  return absl::OkStatus();
}

absl::Status Connection::LeaveWalAsFound() {
  sqlite3_file *wal = nullptr;
  RET_CHECK_EQ(sqlite3_file_control(db_, "main", SQLITE_FCNTL_JOURNAL_POINTER,
                                    static_cast<void *>(&wal)),
               SQLITE_OK);
  // An in-memory database has none.
  if (wal->pMethods == nullptr) return absl::OkStatus();
  sqlite3_int64 size = 0;
  RET_CHECK_EQ(wal->pMethods->xFileSize(wal, &size), SQLITE_OK);
  // An empty one is this connection's own: it goes at the close.
  int keep = size == 0 ? 0 : 1;
  RET_CHECK_EQ(sqlite3_db_config(db_, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, keep,
                                 static_cast<int *>(nullptr)),
               SQLITE_OK);
  return absl::OkStatus();
}

absl::Status Connection::StorageFailure() const {
  // A default-constructed or moved-from connection has none.
  return wal_ == nullptr ? absl::OkStatus() : wal_->failure;
}

absl::Status Connection::MakeDurable() {
  // sqlite3_db_filename is "" for an in-memory or temporary database;
  // ConnectionFactory::Open puts every other one in WAL mode.
  const char *filename = sqlite3_db_filename(db_, "main");
  RET_CHECK(filename != nullptr && filename[0] != '\0')
      << "only a file-backed database has a WAL to make durable";
  // SQLITE_FCNTL_JOURNAL_POINTER gives the sqlite3_file of a database's
  // journal, which in WAL mode is the write-ahead log
  // (https://sqlite.org/c3ref/c_fcntl_begin_atomic_write.html). Callers ask
  // CommittedSinceDurable() first, and the commit it saw opened the WAL.
  sqlite3_file *wal = nullptr;
  RET_CHECK_EQ(sqlite3_file_control(db_, "main", SQLITE_FCNTL_JOURNAL_POINTER,
                                    static_cast<void *>(&wal)),
               SQLITE_OK);
  RET_CHECK(wal != nullptr && wal->pMethods != nullptr)
      << "a commit since the last durable point opened the WAL";
  // An earlier failure, this function's or a checkpoint's, cannot be
  // repaired by fsyncing again (below), so it is every durable point's
  // from then on (formal/durability.tla's `poisoned`, FsyncedDurable).
  RETURN_IF_ERROR(wal_->failure);
  // Why an fsync of the WAL is enough: a commit writes its frames into the
  // WAL (pwrite(2), nothing held back in SQLite) before COMMIT returns, and
  // recovery after a power loss keeps every frame up to the last commit
  // frame whose salt and checksum chain are intact
  // (https://sqlite.org/fileformat2.html#walformat). The header a WAL
  // restart rewrites was fsynced when written (sqlite3.c walFrames,
  // syncHeader). So once this fsync returns, every commit so far is
  // recovered after a power loss, as long as no earlier fsync of the WAL
  // failed (which the check above returns): Linux reports a writeback error
  // once and later fsyncs return 0
  // (Documentation/filesystems/vfs.rst, "Handling errors during writeback",
  // Linux v7.3-rc7), while the pages
  // it could not write may never reach the disk (ext4 records the error and
  // ends the folio's writeback without dirtying it again:
  // fs/ext4/page-io.c:ext4_finish_bio, Linux v7.3-rc7), and recovery stops at
  // that gap. SQLITE_SYNC_NORMAL is what SQLite's own WAL syncs
  // pass at synchronous=NORMAL or FULL.
  // Pinned: FileDataErrorFactsTest.ADescriptorIsToldOnceAndTheNewSizeIsLostExceptOnExt4
  // Pinned: FileDataErrorFactsTest.AnEvictedInodeTakesItsErrorAndTheNewSizeWithIt
  if (int rc = wal->pMethods->xSync(wal, SQLITE_SYNC_NORMAL); rc != SQLITE_OK) {
    wal_->failure = absl::StatusBuilder(Sqlite3ErrorCodeToStatus(rc))
                    << "fsync of the cache database's WAL";
    return wal_->failure;
  }
  ASSIGN_OR_RETURN(durable_version_, DataVersion());
  return absl::OkStatus();
}

absl::StatusOr<bool> Connection::CommittedSinceDurable() const {
  ASSIGN_OR_RETURN(uint32_t version, DataVersion());
  return version != durable_version_;
}

absl::StatusOr<uint32_t> Connection::DataVersion() const {
  unsigned int version = 0;
  int rc =
      sqlite3_file_control(db_, "main", SQLITE_FCNTL_DATA_VERSION, &version);
  RET_CHECK_EQ(rc, SQLITE_OK) << "every connection has a main database";
  return version;
}

absl::Status Connection::Run(std::string_view sql) {
  ASSIGN_OR_RETURN(Statement * stmt, Cached(sql));
  return stmt->ForEachRow([](Statement &) { return absl::OkStatus(); });
}

absl::Status Connection::Exec(std::string_view sql) {
  ASSIGN_OR_RETURN(Statement * stmt, Prepared(sql));
  return stmt->ForEachRow([](Statement &) { return absl::OkStatus(); });
}

absl::Status Connection::ExecScript(std::string_view sql) {
  char *errmsg = nullptr;
  int rc = sqlite3_exec(db_, std::string(sql).c_str(), /*callback=*/nullptr,
                        /*arg=*/nullptr, &errmsg);
  absl::Cleanup free_errmsg = [&errmsg] {
    if (errmsg != nullptr) sqlite3_free(errmsg);
  };
  if (rc == SQLITE_OK) return absl::OkStatus();
  // sqlite3_exec's own errmsg out-param is a separately-allocated copy of
  // essentially the same text sqlite3_errmsg(db_) would give (used by
  // LastErrorStatus() below) -- included too since it sometimes has more
  // context (e.g. which statement in the script failed).
  return absl::StatusBuilder(LastErrorStatus())
         << "sqlite3_exec: " << (errmsg != nullptr ? errmsg : "(no message)");
}

absl::StatusOr<Statement *> Connection::Prepared(std::string_view sql) {
  // SQLite answers some failures by rolling the whole transaction back
  // (SQLITE_FULL, SQLITE_NOMEM, an I/O error, a trigger's RAISE(ROLLBACK):
  // https://sqlite.org/lang_transaction.html, "Response To Errors Within A
  // Transaction"). In a body that passes over one, each later statement would
  // be a transaction of its own, and stay.
  if (savepoint_depth_ > 0 && !InTransaction()) {
    return InternalErrorBuilder()
           << "a failure has undone the whole transaction that this "
              "statement is of: "
           << sql;
  }
  if (!undo_failed_.ok()) {
    if (savepoint_depth_ > 0) return undo_failed_;
    RETURN_IF_ERROR(Undo(/*depth=*/0));
  }
  return Cached(sql);
}

absl::StatusOr<Statement *> Connection::Cached(std::string_view sql) {
  if (auto it = statement_cache_.find(sql); it != statement_cache_.end()) {
    Statement &stmt = *it->second;
    RETURN_IF_ERROR(stmt.Reset());
    RETURN_IF_ERROR(stmt.ClearBindings());
    return &stmt;
  }

  ASSIGN_OR_RETURN(Statement new_stmt, Statement::Prepare(*this, sql));
  auto owned = std::make_unique<Statement>(std::move(new_stmt));
  Statement *raw = owned.get();
  auto [it, inserted] =
      statement_cache_.emplace(std::string(sql), std::move(owned));
  RET_CHECK(inserted);
  return raw;
}

absl::Status Connection::Transaction(absl::FunctionRef<absl::Status()> body,
                                     Durability durability) {
  if (durability == Durability::kNormal || savepoint_depth_ > 0) {
    if (durability == Durability::kSync && !sync_transaction_) {
      return FailedPreconditionErrorBuilder()
             << "Connection::Transaction: a Durability::kSync transaction "
                "cannot nest inside a kNormal one (only the outermost COMMIT "
                "is synced)";
    }
    return RunTransaction(body);
  }
  // Its COMMIT's fsync of the WAL would return 0 whether or
  // not the frames before it reached the disk (MakeDurable).
  RETURN_IF_ERROR(StorageFailure());
  // The safety level can only change outside a transaction (sqlite3.c:
  // "Safety level may not be changed inside a transaction").
  RETURN_IF_ERROR(Exec("PRAGMA synchronous=FULL"));
  sync_transaction_ = true;
  absl::Status status = RunTransaction(body);
  sync_transaction_ = false;
  // It is refused while a transaction that could not be undone is open.
  undo_failed_.Update(Run("PRAGMA synchronous=NORMAL"));
  return status;
}

absl::Status Connection::RunTransaction(
    absl::FunctionRef<absl::Status()> body) {
  int depth = savepoint_depth_;
  if (depth == 0) {
    if (ProtocolEvents *observer = *observer_) {
      observer->SqliteTransaction(sync_transaction_);
    }
    RETURN_IF_ERROR(Exec("BEGIN IMMEDIATE"));
  } else {
    RETURN_IF_ERROR(Exec(absl::StrCat("SAVEPOINT sp_", depth)));
  }
  ++savepoint_depth_;

  absl::Status body_status = body();

  if (savepoint_depth_ != depth + 1) {
    // Invariant violation: body() should only ever change savepoint_depth_
    // via its own correctly-nested Transaction() calls, which always
    // restore it themselves before returning. Restore our own bookkeeping
    // to a known state and unwind rather than risk leaking an open
    // transaction/savepoint because of it.
    absl::Status invariant_status =
        InternalErrorBuilder()
        << "Connection::Transaction: savepoint depth changed unexpectedly "
           "while running body (expected "
        << (depth + 1) << ", got " << savepoint_depth_ << ")";
    savepoint_depth_ = depth;
    return UnwindFailedTransaction(depth, std::move(invariant_status));
  }
  --savepoint_depth_;

  // The body may have passed over a failure whose changes are still there.
  body_status.Update(undo_failed_);
  if (body_status.ok()) {
    absl::Status commit_status =
        Exec(depth == 0 ? std::string("COMMIT")
                        : absl::StrCat("RELEASE SAVEPOINT sp_", depth));
    if (commit_status.ok()) return absl::OkStatus();
    // A COMMIT's failure of the cache's storage may be its fsync of the WAL
    // (a kSync one's, or the header's of a restarted WAL: walFrames in wal.c,
    // SQLite 3.53.4), whose error Linux reports to that fsync only: every
    // later MakeDurable returns it (formal/durability.tla's Phase1Fails).
    if (IsStorageFailure(commit_status)) wal_->failure = commit_status;
    // A failing COMMIT/RELEASE (e.g. SQLITE_BUSY racing a reader) leaves the
    // transaction/savepoint open; unwind it so this connection doesn't stay
    // stuck "in a transaction" for every later Transaction() call.
    return UnwindFailedTransaction(depth, std::move(commit_status));
  }

  return UnwindFailedTransaction(depth, std::move(body_status));
}

absl::Status Connection::RollBack(int depth) {
  // SQLite may have rolled the whole transaction back itself (Prepared).
  if (!InTransaction()) return absl::OkStatus();
  if (depth == 0) return Run("ROLLBACK");
  RETURN_IF_ERROR(Run(absl::StrCat("ROLLBACK TO SAVEPOINT sp_", depth)));
  // ROLLBACK TO leaves the savepoint on the stack (so further statements
  // can retry within it); we always treat a failed Transaction() as fully
  // unwound, so also release it.
  return Run(absl::StrCat("RELEASE SAVEPOINT sp_", depth));
}

absl::Status Connection::Undo(int depth) {
  undo_failed_ = RollBack(depth);
  // A kSync one's level, which would make each later commit an fsync.
  if (depth == 0) undo_failed_.Update(Run("PRAGMA synchronous=NORMAL"));
  return undo_failed_;
}

absl::Status Connection::UnwindFailedTransaction(int depth,
                                                 absl::Status status) {
  if (absl::Status undone = Undo(depth); !undone.ok()) {
    LOG(WARNING) << "rolling back a failed transaction failed, no statement "
                    "runs until it has succeeded: "
                 << undone;
  }
  return status;
}

int64_t Connection::LastInsertRowId() const {
  return sqlite3_last_insert_rowid(db_);
}

int64_t Connection::Changes() const { return sqlite3_changes64(db_); }
int64_t Connection::TotalChanges() const {
  return sqlite3_total_changes64(db_);
}

void Connection::set_observer(ProtocolEvents *observer) {
  *observer_ = observer;
}

bool Connection::InTransaction() const {
  return sqlite3_get_autocommit(db_) == 0;
}

// --- ConnectionFactory ----------------------------------------------------

namespace {

absl::Status ApplyOpenPragmas(Connection &conn,
                              const ConnectionFactory &factory) {
  // Before the database is first read, or SQLite has made the -shm file.
  if (factory.only_user || factory.only_look) {
    RETURN_IF_ERROR(conn.Exec("PRAGMA locking_mode=EXCLUSIVE"));
  }
  if (factory.only_look) {
    RETURN_IF_ERROR(conn.Exec("PRAGMA query_only=ON"));
  }
  // SQLite answers journal_mode=WAL with the journal mode it ended up in,
  // not an error, when it cannot switch: "memory" for an in-memory or
  // temporary database (fine: nothing about it needs to be durable), and
  // the old mode (e.g. "delete") for a file whose VFS cannot provide WAL's
  // shared memory. A file-backed cache must not run like that: dcfs's
  // durability rules (synchronous=NORMAL, the kSync commit of phase 1)
  // assume WAL, and in rollback-journal mode a NORMAL commit is not
  // durable (audit crash F9).
  std::string journal_mode;
  {
    ASSIGN_OR_RETURN(Statement mode,
                     Statement::Prepare(conn, factory.only_look
                                                  ? "PRAGMA journal_mode"
                                                  : "PRAGMA journal_mode=WAL"));
    ASSIGN_OR_RETURN(bool has_row, mode.Step());
    RET_CHECK(has_row) << "PRAGMA journal_mode=WAL returned no row";
    journal_mode = mode.Column<std::string>(0);
  }
  // sqlite3_db_filename is "" for an in-memory or temporary database.
  const char *filename = sqlite3_db_filename(conn.Get(), "main");
  const bool file_backed = filename != nullptr && filename[0] != '\0';
  if (file_backed && journal_mode != "wal") {
    return FailedPreconditionErrorBuilder()
           << "Cannot put " << filename
           << " in WAL mode (PRAGMA journal_mode=WAL left it in "
              "journal_mode="
           << journal_mode
           << "); keep the cache database on a local filesystem that supports "
              "shared memory";
  }

  RETURN_IF_ERROR(conn.Exec("PRAGMA synchronous=NORMAL"));
  RETURN_IF_ERROR(conn.Exec("PRAGMA foreign_keys=ON"));
  // No busy_timeout (SQLite's default is none): one daemon owns a cache
  // database (the flock main.cc takes), so a lock that is not free is a
  // reader that overlaps the shutdown checkpoint or a bug, and either gets an
  // immediate, clear error, not a retry that waits out a timer (style guide,
  // "no timers"). No busy handler is set anywhere else.
  RETURN_IF_ERROR(conn.Exec("PRAGMA temp_store=MEMORY"));
  return absl::OkStatus();
}

// SQLite's autocheckpoint with its result kept (row F1581): SQLite's own
// hook (sqlite3WalDefaultHook in main.c, SQLite 3.53.4) runs this PASSIVE
// checkpoint at its threshold and drops the result. The checkpoint fsyncs the
// WAL, then the database file (walCheckpoint in wal.c), and an error Linux
// reported there is gone from the next fsync (see MakeDurable). Only a
// failure of the cache's storage is kept: SQLITE_LOCKED (a statement still
// reads: sqlite3BtreeCheckpoint in btree.c) or SQLITE_BUSY (another
// connection checkpoints) fsynced nothing. Returns SQLITE_OK: an error would
// fail the statement whose commit already stands
// (https://sqlite.org/c3ref/wal_hook.html).
int CheckpointAfterCommit(void *absl_nonnull arg, ::sqlite3 *absl_nonnull db,
                          const char *absl_nonnull db_name, int frames) {
  WalState &state = *static_cast<WalState *>(arg);
  if (frames < state.autocheckpoint_frames) return SQLITE_OK;
  // With SQLITE_OPEN_EXRESCODE the code is the extended one.
  int rc = sqlite3_wal_checkpoint_v2(db, db_name, SQLITE_CHECKPOINT_PASSIVE,
                                     /*pnLog=*/nullptr, /*pnCkpt=*/nullptr);
  if (StorageFailed(rc)) {
    state.failure =
        absl::StatusBuilder(MakeSqliteStatus(rc, sqlite3_errmsg(db)))
        << "SQLite's checkpoint of the cache database after a commit";
  }
  return SQLITE_OK;
}

// The frames from which SQLite's own hook checkpoints: what PRAGMA
// wal_autocheckpoint reports while that hook is installed (pragma.c,
// SQLite 3.53.4), SQLITE_DEFAULT_WAL_AUTOCHECKPOINT unless set.
absl::StatusOr<int> AutocheckpointFrames(Connection &conn) {
  ASSIGN_OR_RETURN(Statement pragma,
                   Statement::Prepare(conn, "PRAGMA wal_autocheckpoint"));
  ASSIGN_OR_RETURN(bool has_row, pragma.Step());
  RET_CHECK(has_row) << "PRAGMA wal_autocheckpoint returned no row";
  return pragma.Column<int>(0);
}

}  // namespace

absl::StatusOr<Connection> ConnectionFactory::Open() const {
  ::sqlite3 *db = nullptr;
  int rc = sqlite3_open_v2(path.c_str(), &db,
                           flags | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_EXRESCODE,
                           vfs_name.empty() ? nullptr : vfs_name.c_str());
  if (db == nullptr) {
    // sqlite3_open_v2 failed before it could even allocate a handle (e.g.
    // OOM) -- there's no db handle left to pull a detailed errmsg from.
    RET_CHECK_NE(rc, SQLITE_OK);
    return Sqlite3ErrorCodeToStatus(rc);
  }
  // Wrap the handle immediately, even on failure, so ~Connection closes it --
  // sqlite3_open_v2 can allocate a (broken) db object even when it reports
  // an error.
  Connection conn(*db);
  if (rc != SQLITE_OK) return conn.LastErrorStatus();

  // Before anything reads the log, or the close of a look whose reading it
  // failed would still copy it into the database. LeaveWalAsFound has the last
  // word below.
  if (only_look) {
    RET_CHECK_EQ(sqlite3_db_config(db, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1,
                                   static_cast<int *>(nullptr)),
                 SQLITE_OK);
  }
  RETURN_IF_ERROR(ApplyOpenPragmas(conn, *this));
  if (only_look) RETURN_IF_ERROR(conn.LeaveWalAsFound());
  ASSIGN_OR_RETURN(int frames, AutocheckpointFrames(conn));
  conn.wal_ =
      std::make_unique<WalState>(WalState{.autocheckpoint_frames = frames});
  // Replaces SQLite's own hook (sqlite3_wal_autocheckpoint installs it with
  // sqlite3_wal_hook; each replaces the other: main.c, SQLite 3.53.4).
  sqlite3_wal_hook(db, &CheckpointAfterCommit, conn.wal_.get());
  ASSIGN_OR_RETURN(conn.durable_version_, conn.DataVersion());
  return conn;
}

}  // namespace dcfs::sqlite3
