// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SQLITE_H_
#define DCFS_SQLITE_H_

#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "sqlite3.h"

// The C sqlite3 API declares a type named `sqlite3` (see <sqlite3.h>) at
// global scope, so this namespace cannot also be named `sqlite3` at global
// scope. Nest it under `dcfs` instead.
namespace dcfs {
class ProtocolEvents;

namespace sqlite3 {

class Connection;
class Statement;
struct ConnectionFactory;
struct WalState;

// How durable a Connection::Transaction()'s COMMIT must be.
enum class Durability {
  // The connection's default, synchronous=NORMAL (see ConnectionFactory):
  // in WAL mode a commit reaches the WAL with write(2) but is not fsynced,
  // so a power loss (not a process crash) can roll back a suffix of
  // recently committed transactions. Every surviving state is still a
  // consistent prefix of the committed ones (the WAL's chained frame
  // checksums guarantee that).
  kNormal,
  // synchronous=FULL for this one transaction: in WAL mode the WAL is
  // fsynced as part of the COMMIT (sqlite3.c sqlite3WalFrames: `isCommit &&
  // WAL_SYNC_FLAGS(sync_flags)` -> sqlite3OsSync, with the commit sync flags
  // set only when the pager's fullSync is, i.e. synchronous >= FULL), so
  // once Transaction() returns OK the transaction -- and, WAL frames being
  // appended in order, every transaction committed before it -- survives a
  // power loss. Costs one fdatasync of the WAL (plus a device cache flush).
  kSync,
};

// Trait used to give Bind()/Column() a single overload that handles
// std::optional<T> generically (bind NULL / report nullopt for an empty
// optional, delegate to the T overload otherwise), instead of writing out
// every T x optional<T> combination by hand.
template <typename T>
struct IsOptional : std::false_type {};
template <typename T>
struct IsOptional<std::optional<T>> : std::true_type {
  using value_type = T;
};

// A single prepared SQL statement. Owns a `sqlite3_stmt*`.
//
// Statements are move-only and are meant to live exactly one place: inside
// the statement cache of a Connection (see Connection::Prepared()). No
// other class should hold a Statement member -- ask the owning Connection
// for one instead.
//
// See https://www.sqlite.org/c3ref/stmt.html
class Statement {
 public:
  Statement() = default;
  ~Statement();

  // Prepares `sql` against `db`. Only a single SQL statement may appear in
  // `sql`; trailing text after it is an error. Most callers should go
  // through Connection::Prepared() instead, which caches and resets
  // statements for reuse rather than preparing a fresh one every time.
  static absl::StatusOr<Statement> Prepare(Connection &db, std::string_view sql,
                                           unsigned int flags = 0);

  // The return status from Reset indicates whether or not the previous
  // evaluation of this prepared statement completed successfully.
  //
  // Any SQL statement variables that had values bound to them retain their
  // values -- see ClearBindings to also remove those.
  absl::Status Reset();

  // Resets all host parameters to NULL. Does not affect Step()'s position;
  // call Reset() (or Step() to completion) for that.
  absl::Status ClearBindings();

  // Bind() overloads. The leftmost SQL parameter has an index of 1, not 0.
  absl::Status Bind(int index, int64_t value);
  absl::Status Bind(int index, int value);
  // Stored as the int64 bit pattern of `value` (i.e. via std::bit_cast);
  // SQLite has no native unsigned integer type. Column<uint64_t> reverses
  // this, so values round-trip exactly, but the value stored in the
  // database is a signed 64-bit integer whose bit pattern happens to equal
  // `value` -- other tools reading the column directly will see it as
  // (possibly negative) int64.
  absl::Status Bind(int index, uint64_t value);
  absl::Status Bind(int index, double value);
  // Bound as the integer 0 or 1.
  absl::Status Bind(int index, bool value);
  // Text must be UTF-8. The bytes are copied (SQLITE_TRANSIENT), so `value`
  // need not outlive this call.
  absl::Status Bind(int index, std::string_view value);
  // Binds a BLOB. The bytes are copied (SQLITE_TRANSIENT). An empty span
  // binds a zero-length BLOB, not SQL NULL -- use Null()/nullopt for NULL.
  absl::Status Bind(int index, std::span<const uint8_t> value);
  // Binds SQL NULL. Same effect as Null(index).
  absl::Status Bind(int index, std::nullopt_t);
  absl::Status Null(int index);
  // Binds NULL for an empty optional, or delegates to the Bind() overload
  // for T otherwise.
  template <typename T>
    requires IsOptional<T>::value
  absl::Status Bind(int index, const T &value);

  // Binds args... to parameters 1..sizeof...(args), in order. Stops (without
  // binding the rest) at the first failing Bind() and returns its status.
  template <typename... Args>
  absl::Status BindAll(Args &&...args);

  // Column() overloads for reading the current row. The leftmost column of
  // the result set has index 0. Undefined if there is no current row (i.e.
  // Step() has not been called, or last returned false) or if `index` is out
  // of range.
  template <std::same_as<int64_t> T>
  T Column(int index);
  template <std::same_as<int> T>
  T Column(int index);
  // Reverses Bind(index, uint64_t) -- see its comment.
  template <std::same_as<uint64_t> T>
  T Column(int index);
  template <std::same_as<double> T>
  T Column(int index);
  template <std::same_as<std::string> T>
  T Column(int index);
  // Valid until the next call to Step(), Reset(), or a type conversion of
  // this same column (e.g. calling Column<std::string>() on it).
  template <std::same_as<std::string_view> T>
  T Column(int index);
  template <std::same_as<std::vector<uint8_t>> T>
  T Column(int index);
  // nullopt iff the column is SQL NULL (checked via ColumnIsNull(), not by
  // inferring NULL from an empty/zero value -- this is what correctly tells
  // apart NULL from e.g. a zero-length blob). Otherwise delegates to
  // Column<T>().
  template <typename T>
    requires IsOptional<T>::value
  T Column(int index);

  // The integer in the column as a type narrower than SQLite's 64 bits, or
  // the error a malformed column gives (InvalidArgument, naming the column
  // and its value) if it does not fit: a value cut to T would pass for
  // another one. A bool is 0 or 1 and nothing else: a damaged flag is no
  // "yes". There is no Column<bool>, which could only guess. NULL reads as 0
  // (false), as Column<int64_t> reads it.
  template <std::integral T>
    requires(sizeof(T) < sizeof(int64_t))
  absl::StatusOr<T> ColumnInRange(int index);

  bool ColumnIsNull(int index);

  // Advances to the next row. Returns true if a row is now available (and
  // its columns may be read via Column()), false if the statement has
  // finished (SQLITE_DONE).
  absl::StatusOr<bool> Step();

  // Steps until done, calling fn(*this) once per row in order. Stops and
  // returns the first error encountered, from either Step() or fn(). Resets
  // the statement (but does not clear bindings) before returning, whether or
  // not that happened successfully.
  absl::Status ForEachRow(absl::FunctionRef<absl::Status(Statement &)> fn);

  // For statements that produce no rows (e.g. INSERT/UPDATE/DELETE without a
  // RETURNING clause): steps once, expecting SQLITE_DONE, then resets.
  absl::Status ExecuteOnce();

  // https://www.sqlite.org/c3ref/expanded_sql.html
  std::string_view Sql() const;
  // For logging only (VLOG(3)) -- expands bound parameter values into the
  // SQL text, which is not cheap.
  std::string ExpandedSql() const;

  sqlite3_stmt *absl_nullable Get() const;

  Statement(Statement &&) noexcept;
  Statement(const Statement &) = delete;
  Statement &operator=(Statement &&) noexcept;
  Statement &operator=(const Statement &) = delete;

 private:
  // `observer`: Connection::observer()'s.
  Statement(sqlite3_stmt &stmt, ProtocolEvents *absl_nullable const &observer);

  // Of a Statement() with no statement.
  static constexpr ProtocolEvents *absl_nullable kNoObserver = nullptr;

  // Builds the absl::Status for a failing sqlite3_* return code `rc`
  // produced against this statement, pulling the detailed message from the
  // owning connection (via sqlite3_db_handle). Returns OkStatus() for
  // SQLITE_OK.
  absl::Status StatusFromRc(int rc) const;

  // The size of the column's text or blob, which SQLite counts in an int that
  // is never negative (https://www.sqlite.org/c3ref/column_blob.html).
  size_t ColumnBytes(int index) {
    return static_cast<size_t>(sqlite3_column_bytes(stmt_, index));
  }

  // ColumnInRange's error. Out of line: the success path is a compare.
  absl::Status OutOfRange(int index, int64_t value) const;

  sqlite3_stmt *absl_nullable stmt_ = nullptr;
  ProtocolEvents *absl_nullable const *absl_nonnull observer_ = &kNoObserver;
};

// A single SQLite connection. Move-only: exactly one Connection should own a
// given `sqlite3*` handle at a time. Not thread-safe -- today dcfs is
// single-threaded, and later each thread/coroutine-runner is expected to
// have its own Connection (hence SQLITE_OPEN_NOMUTEX and no assumption
// anywhere in this file about the default VFS).
class Connection {
 public:
  Connection();
  ~Connection();

  // Runs `sql` (which must be a single statement) to completion, discarding
  // any rows it produces. For statement-less DDL/pragmas; for anything that
  // takes parameters or returns rows you care about, use Prepared() instead.
  absl::Status Exec(std::string_view sql);

  // Runs `sql` as a script of any number of `;`-separated statements (via
  // sqlite3_exec), discarding any rows they produce. Unlike Exec(), none of
  // the statements can take bound parameters -- this is meant for running
  // schema DDL (e.g. applying schema.sql) in one call, not for anything
  // parameterized.
  absl::Status ExecScript(std::string_view sql);

  // Returns a RESET, unbound (all bindings cleared) prepared statement for
  // `sql`, from this connection's statement cache. Preparing the same SQL
  // text twice returns the *same* underlying Statement -- do not hold the
  // returned pointer across another Prepared() call for the same SQL, since
  // that call will reset and clear the bindings out from under you.
  absl::StatusOr<Statement *absl_nonnull> Prepared(std::string_view sql);

  // Runs `body` inside a transaction: BEGIN IMMEDIATE, then COMMIT if body()
  // returns OK, else ROLLBACK and return body's status. If the ROLLBACK fails
  // too, that is logged, and no statement runs before one has succeeded: the
  // next Prepared() tries again (undo_failed_). Nor does one of `body` run
  // after a failure that SQLite answered by undoing all of the transaction.
  // A Transaction() called
  // from within another Transaction()'s body nests via SAVEPOINT/RELEASE/
  // ROLLBACK TO instead of BEGIN/COMMIT/ROLLBACK. `body` must not itself
  // suspend (e.g. no coroutine suspension points inside it).
  //
  // `durability` (see Durability) applies to the outermost transaction's
  // COMMIT. SQLite refuses to change the safety level inside a transaction
  // ("Safety level may not be changed inside a transaction"), so kSync
  // issues `PRAGMA synchronous=FULL` just before BEGIN and restores
  // `PRAGMA synchronous=NORMAL` (the connection default) after the
  // COMMIT/ROLLBACK, whatever the outcome; neither pragma does I/O. A
  // nested Transaction() asking for kSync inside an outer kNormal one is a
  // FailedPrecondition error (its commit is the outer one's, which would
  // not be synced); inside an outer kSync one it simply nests. A connection
  // that holds a failure of the cache's storage (StorageFailure) refuses an
  // outermost kSync one with it, before BEGIN: its COMMIT's fsync would
  // return 0 though the WAL may have a gap on disk (MakeDurable), so it
  // would claim a durability it cannot give. A kNormal one,
  // which claims none, still runs.
  absl::Status Transaction(absl::FunctionRef<absl::Status()> body,
                           Durability durability = Durability::kNormal);

  // While one lives, the reads outside a Transaction() share the lock of the
  // database, and its view of it, where each would take its own: SQLite has
  // both for as long as some statement is at a row, so the first read that ends
  // at one (EndRow) is left there. That is until EndReads(), which a
  // Transaction(), a statement that writes and a checkpoint call, and the
  // caller before each wait: a view that stays open keeps the WAL from starting
  // over. When the statement left at its row is prepared again, the next read
  // takes the lock anew. The end of one inside another ends the reads too, and
  // the outer's go on sharing after it: requests nest in a backing call
  // (protocol_events.h).
  class SharedReads {
   public:
    explicit SharedReads(Connection &conn)
        : conn_(conn), outer_(std::exchange(conn.share_reads_, true)) {}
    ~SharedReads() {
      if (conn_.ReadsOpen()) conn_.EndReads();
      conn_.share_reads_ = outer_;
    }
    SharedReads(const SharedReads &) = delete;
    SharedReads &operator=(const SharedReads &) = delete;
    SharedReads(SharedReads &&) = delete;
    SharedReads &operator=(SharedReads &&) = delete;

   private:
    Connection &conn_;
    bool outer_;  // Whether one outside it lives.
  };

  // Ends the use of `stmt`, one of Prepared()'s, whose last Step() gave the
  // only row it is asked for, or none, or failed: resets it, or leaves it at
  // its row to hold the lock (SharedReads). A failure since that step, or its
  // own, is the result.
  absl::Status EndRow(Statement &stmt);

  // Lets go of the lock that the reads share, if they have it.
  void EndReads();
  // Whether reads hold the lock now.
  bool ReadsOpen() const { return held_read_ != nullptr; }

  int64_t LastInsertRowId() const;
  int64_t Changes() const;
  // The rows that this connection inserted, changed or deleted since it was
  // opened, in a transaction that was rolled back too: while it stays, no row
  // changed (sqlite.org/c3ref/total_changes.html).
  int64_t TotalChanges() const;
  // True iff a transaction (started by us, or otherwise) is active.
  bool InTransaction() const;

  // The testonly observer's cost counters (dcfs/protocol_events.h,
  // ProtocolEvents::SqliteStep and SqliteTransaction; step 26.4b): every
  // statement stepped on this connection and every outermost transaction
  // begun is reported to `observer` (null: none), also a statement prepared
  // before this call or outside the cache. Context's Observe sets it.
  void set_observer(ProtocolEvents *absl_nullable observer);
  // Where the observer is kept: it stays there when the Connection moves, for
  // the statements, none of which outlives the Connection.
  ProtocolEvents *absl_nullable const &observer() const { return *observer_; }

  // The clean shutdown's WAL checkpoint (sqlite3_wal_checkpoint_v2,
  // SQLITE_CHECKPOINT_TRUNCATE): copies every frame into the database file
  // and truncates the WAL to zero bytes, or fails (SQLITE_BUSY, Unavailable)
  // while another connection reads. A no-op when the database is not in WAL
  // mode (an in-memory one). It fsyncs the WAL first (walCheckpoint in
  // wal.c, SQLite 3.53.4): a failure of the cache's storage is held, as
  // MakeDurable's is.
  absl::Status Checkpoint();

  // A durable point: fsyncs the WAL, after which every transaction committed
  // so far survives a power loss. Internal for a database with no WAL (an
  // in-memory one); a failed fsync is the sqlite3 error (EIO to the kernel)
  // and leaves CommittedSinceDurable() true. So does every later call, and
  // so does every call after a Transaction()'s COMMIT or SQLite's
  // checkpoint after a commit failed on the cache's storage: no later fsync
  // of the WAL can tell whether the pages reached the disk (sqlite.cc says
  // why; row F1581). The connection holds the failure until it closes
  // (formal/durability.tla's `poisoned`).
  absl::Status MakeDurable();

  // Until a Checkpoint(), Close() leaves a write-ahead log that a crash left
  // as it is, where the last connection to close would otherwise copy it into
  // the database file and delete it (sqlite3WalClose in wal.c, SQLite 3.53.4):
  // for a database that may turn out not to be this connection's to change.
  absl::Status LeaveWalAsFound();

  // The failure of the cache's storage this connection holds (an fsync of
  // the WAL that failed, in MakeDurable, a kSync COMMIT, SQLite's
  // checkpoint after a commit or Checkpoint), still after Close(); OK while
  // there is none. Dcfs ends the daemon on it and renames the
  // database's files aside (main.cc), so that no later run recovers a WAL
  // with a gap (formal/durability.tla's `poisoned`).
  absl::Status StorageFailure() const;

  // Whether a transaction committed since the last MakeDurable() (or since
  // the connection opened). Read from SQLite's data version
  // (SQLITE_FCNTL_DATA_VERSION), which every commit moves. A kSync commit
  // moves it too, though it fsynced the WAL: so does a kSync transaction
  // that wrote nothing, with no fsync (sqlite3.c, sqlite3PagerCommitPhaseOne
  // returns before the WAL is written; phase two moves the version), so the
  // version cannot tell the two apart and a MakeDurable() after a kSync
  // commit is redundant but harmless.
  absl::StatusOr<bool> CommittedSinceDurable() const;

  ::sqlite3 *absl_nullable Get() const;

  // Finalizes cached statements and closes the underlying database. Safe to
  // call more than once. A connection that holds a failure of the cache's
  // storage (StorageFailure) closes without SQLite's checkpoint on close,
  // which would copy the WAL's frames into the database file and delete
  // the WAL (sqlite3WalClose in wal.c, SQLite 3.53.4): its files stay as
  // the failure left them, for forensics. The destructor
  // calls this and discards any error, since there is nowhere useful to
  // report it -- call Close() explicitly if you need to observe failures
  // (e.g. SQLITE_BUSY from a statement this connection didn't itself
  // cache).
  absl::Status Close();

  Connection(Connection &&) noexcept;
  Connection(const Connection &) = delete;
  Connection &operator=(Connection &&) noexcept;
  Connection &operator=(const Connection &) = delete;

 private:
  friend class Statement;
  friend struct ConnectionFactory;

  explicit Connection(::sqlite3 &db);

  // Builds the absl::Status for the most recent failing call on this
  // connection's handle (sqlite3_extended_errcode + sqlite3_errmsg).
  absl::Status LastErrorStatus() const;

  // Prepared() and Exec() without the look at undo_failed_.
  absl::StatusOr<Statement *absl_nonnull> Cached(std::string_view sql);
  absl::Status Run(std::string_view sql);

  // Rolls back the transaction (`depth` 0) or the savepoint at nesting level
  // `depth` (see Transaction()) that a failure left open.
  absl::Status RollBack(int depth);

  // RollBack(depth), and at 0 the safety level of a kNormal transaction again;
  // undo_failed_ keeps the failure of either.
  absl::Status Undo(int depth);

  // Undo(depth), its failure logged; returns `status`. Used by Transaction()
  // both when body() fails and when a successful body()'s COMMIT/RELEASE
  // itself fails -- either way, the transaction/savepoint must not be left
  // open.
  absl::Status UnwindFailedTransaction(int depth, absl::Status status);

  // Transaction() without the durability handling.
  absl::Status RunTransaction(absl::FunctionRef<absl::Status()> body);

  absl::StatusOr<uint32_t> DataVersion() const;

  ::sqlite3 *absl_nullable db_ = nullptr;
  std::unique_ptr<ProtocolEvents *absl_nullable> absl_nonnull observer_ =
      std::make_unique<ProtocolEvents *>(nullptr);
  // Owns every Statement handed out by Prepared(). unique_ptr so that
  // pointers returned by Prepared() stay valid across map rehashes.
  absl::flat_hash_map<std::string, std::unique_ptr<Statement>> statement_cache_;
  // Number of Transaction() calls currently nested (0 = no transaction
  // open). Only Transaction() touches this.
  int savepoint_depth_ = 0;
  // Whether a SharedReads lives, and the statement of statement_cache_ that is
  // left at its row.
  bool share_reads_ = false;
  Statement *absl_nullable held_read_ = nullptr;
  // Whether the outermost open Transaction() was started with
  // Durability::kSync.
  bool sync_transaction_ = false;
  // Why a failed transaction's changes could not be undone, or a kSync one's
  // safety level, if so: SQLite
  // needs memory to prepare ROLLBACK, and to prepare it again once the schema
  // has changed. They are then in the open transaction yet, where a read would
  // see them and a COMMIT keep them. So Prepared gives out no statement before
  // it has rolled them back, and an enclosing Transaction() fails.
  absl::Status undo_failed_;
  // DataVersion() at the last MakeDurable(), or at the open.
  uint32_t durable_version_ = 0;

  // The state of the wal hook ConnectionFactory::Open installs (sqlite.cc):
  // the failure every later MakeDurable() returns. On the heap, so that the
  // hook's argument stays put when the Connection moves.
  std::unique_ptr<WalState> wal_;
};

// Opens a Connection. Nothing in Connection may assume the default VFS, so
// this is the only way to create one -- construct a ConnectionFactory naming
// the VFS (or leave vfs_name empty for the default) and call Open().
struct ConnectionFactory {
  std::string path;
  int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
  // Empty means the default VFS.
  std::string vfs_name = {};

  // Opens `path` via sqlite3_open_v2 (always OR'd with SQLITE_OPEN_NOMUTEX
  // and SQLITE_OPEN_EXRESCODE) and applies dcfs's standard pragmas:
  // journal_mode=WAL (required for a file-backed database: FailedPrecondition
  // if SQLite keeps it in another mode; an in-memory or temporary one stays
  // in "memory" mode), synchronous=NORMAL, foreign_keys=ON,
  // temp_store=MEMORY, and no busy timeout: a lock that is not free is an
  // immediate SQLITE_BUSY (Unavailable).
  absl::StatusOr<Connection> Open() const;
};

inline constexpr std::string_view kSqliteTypeUrl =
    "rus.har.mn/dcfs/status/sqlite";

// Maps a raw sqlite3 (extended) result code to the absl::StatusCode dcfs
// uses to represent it.
absl::StatusCode Sqlite3ErrorCodeToCanonical(int err);

// Builds a Status from a raw sqlite3 (extended) result code alone (i.e. with
// no live connection/statement to pull sqlite3_errmsg's more detailed text
// from -- callers with one should prefer building the Status from
// sqlite3_errmsg instead). The extended code is attached as a payload under
// kSqliteTypeUrl; see GetSqliteCodeFromStatus.
absl::Status Sqlite3ErrorCodeToStatus(int err);

// Recovers the sqlite3 extended result code from a Status produced by this
// file (i.e. one with a kSqliteTypeUrl payload).
absl::StatusOr<int> GetSqliteCodeFromStatus(const absl::Status &status);

// Whether `status` is a failure of the cache database's own storage (its
// disk failed a read or a write, or its filesystem refused one), which
// reaches the kernel as EIO: a SQLite status whose primary code is
// SQLITE_IOERR, SQLITE_READONLY or SQLITE_CORRUPT. False for an OK status
// and for one not built here.
bool IsStorageFailure(const absl::Status &status);

// Whether `status` is SQLite's word that what the database's file holds is
// damaged. It says so too of a read that its filesystem answered with EIO
// (unixRead, SQLITE_IOERR_CORRUPTFS): the two cannot be told apart here.
bool SaysCorrupt(const absl::Status &status);
// Whether SQLite says that another connection's lock is in the way.
bool SaysLocked(const absl::Status &status);

// While it lives, notes each time that SQLite, in any connection of the
// process, asks for memory and gets none. It does not always say so to whom it
// answers: integrity_check has a page that it got no memory for among its
// findings. SQLite's allocator tells its error log (sqlite3MemMalloc and
// sqlite3MemRealloc, mem1.c, SQLite 3.53.4; fsck_test,
// TooLittleMemoryForAPageIsNoDamage). One at a time, in one thread.
class OutOfMemoryWatch {
 public:
  OutOfMemoryWatch();
  OutOfMemoryWatch(const OutOfMemoryWatch &) = delete;
  OutOfMemoryWatch &operator=(const OutOfMemoryWatch &) = delete;
  OutOfMemoryWatch(OutOfMemoryWatch &&) = delete;
  OutOfMemoryWatch &operator=(OutOfMemoryWatch &&) = delete;
  ~OutOfMemoryWatch();

  // True too if it cannot tell.
  bool ran_out() const { return ran_out_; }

 private:
  bool ran_out_;
};

// Implementation details below.

template <typename T>
  requires IsOptional<T>::value
absl::Status Statement::Bind(int index, const T &value) {
  if (!value.has_value()) return Null(index);
  return Bind(index, *value);
}

template <typename... Args>
absl::Status Statement::BindAll(Args &&...args) {
  absl::Status status;
  // [[maybe_unused]]: with zero arguments the fold below expands to nothing
  // and -Wunused-but-set-variable would otherwise fire under -Werror.
  [[maybe_unused]] int index = 0;
  [[maybe_unused]] auto bind_one = [&](auto &&value) {
    if (!status.ok()) return;
    ++index;
    status = Bind(index, std::forward<decltype(value)>(value));
  };
  (bind_one(std::forward<Args>(args)), ...);
  return status;
}

template <std::same_as<int64_t> T>
T Statement::Column(int index) {
  return sqlite3_column_int64(stmt_, index);
}

template <std::same_as<int> T>
T Statement::Column(int index) {
  return sqlite3_column_int(stmt_, index);
}

template <std::same_as<uint64_t> T>
T Statement::Column(int index) {
  return std::bit_cast<uint64_t>(sqlite3_column_int64(stmt_, index));
}

template <std::same_as<double> T>
T Statement::Column(int index) {
  return sqlite3_column_double(stmt_, index);
}

template <std::same_as<std::string> T>
T Statement::Column(int index) {
  const unsigned char *text = sqlite3_column_text(stmt_, index);
  size_t len = ColumnBytes(index);
  if (text == nullptr) return std::string();
  return std::string(reinterpret_cast<const char *>(text), len);
}

template <std::same_as<std::string_view> T>
T Statement::Column(int index) {
  const unsigned char *text = sqlite3_column_text(stmt_, index);
  size_t len = ColumnBytes(index);
  if (text == nullptr) return std::string_view();
  return std::string_view(reinterpret_cast<const char *>(text), len);
}

template <std::same_as<std::vector<uint8_t>> T>
T Statement::Column(int index) {
  const void *blob = sqlite3_column_blob(stmt_, index);
  size_t len = ColumnBytes(index);
  if (blob == nullptr || len == 0) return std::vector<uint8_t>();
  std::span<const uint8_t> bytes =
      SpanOf(static_cast<const uint8_t *>(blob), len);
  return std::vector<uint8_t>(bytes.begin(), bytes.end());
}

template <std::integral T>
  requires(sizeof(T) < sizeof(int64_t))
absl::StatusOr<T> Statement::ColumnInRange(int index) {
  int64_t value = sqlite3_column_int64(stmt_, index);
  // std::in_range takes no bool.
  bool in_range = false;
  if constexpr (std::same_as<T, bool>) {
    in_range = value == 0 || value == 1;
  } else {
    in_range = std::in_range<T>(value);
  }
  if (!in_range) return OutOfRange(index, value);
  return static_cast<T>(value);
}

template <typename T>
  requires IsOptional<T>::value
T Statement::Column(int index) {
  if (ColumnIsNull(index)) return std::nullopt;
  return Column<typename IsOptional<T>::value_type>(index);
}

}  // namespace sqlite3
}  // namespace dcfs

#endif  // DCFS_SQLITE_H_
