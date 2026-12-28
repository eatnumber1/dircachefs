// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/sqlite.h"

#include <sys/stat.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/log/globals.h"
#include "absl/log/log.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/cord.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/protocol_events.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs::sqlite3 {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

std::string TestTmpFile(std::string_view name) {
  const char *tmpdir = std::getenv("TEST_TMPDIR");
  if (tmpdir == nullptr) {
    ADD_FAILURE() << "TEST_TMPDIR must be set when running under bazel test";
    return std::string(name);
  }
  return absl::StrCat(tmpdir, "/", name);
}

absl::StatusOr<Connection> OpenMemory() {
  return ConnectionFactory{.path = ":memory:"}.Open();
}

// The rows of `conn`'s table t.
absl::StatusOr<int64_t> CountRows(Connection &conn) {
  ASSIGN_OR_RETURN(Statement * stmt, conn.Prepared("SELECT COUNT(*) FROM t"));
  ASSIGN_OR_RETURN(bool has_row, stmt->Step());
  RET_CHECK(has_row);
  int64_t count = stmt->Column<int64_t>(0);
  RETURN_IF_ERROR(stmt->Reset());
  return count;
}

TEST(ConnectionTest, OpensInMemoryDatabase) {
  ASSERT_THAT(OpenMemory(), IsOk());
}

TEST(ConnectionTest, OpensFileBackedDatabase) {
  std::string path = TestTmpFile("file_backed.sqlite");
  ASSERT_THAT(ConnectionFactory{.path = path}.Open(), IsOk());
}

TEST(ConnectionTest, FileBackedReportsWalAndForeignKeys) {
  std::string path = TestTmpFile("wal_check.sqlite");
  ASSERT_OK_AND_ASSIGN(Connection conn, ConnectionFactory{.path = path}.Open());

  ASSERT_OK_AND_ASSIGN(Statement * mode_stmt,
                       conn.Prepared("PRAGMA journal_mode"));
  ASSERT_THAT(mode_stmt->Step(), IsOkAndHolds(true));
  EXPECT_EQ(mode_stmt->Column<std::string>(0), "wal");
  ASSERT_THAT(mode_stmt->Step(), IsOkAndHolds(false));

  ASSERT_OK_AND_ASSIGN(Statement * fk_stmt,
                       conn.Prepared("PRAGMA foreign_keys"));
  ASSERT_THAT(fk_stmt->Step(), IsOkAndHolds(true));
  EXPECT_EQ(fk_stmt->Column<int>(0), 1);
  ASSERT_THAT(fk_stmt->Step(), IsOkAndHolds(false));
}

// Step 15.6b (no timers): a connection has no busy timeout, and no busy
// handler, so a lock another connection holds is an error at once, not a retry
// that waits for a timer. One daemon owns a cache database; a second writer is
// a bug or an administrator's tool, and the error says so.
TEST(ConnectionTest, ThereIsNoBusyTimeout) {
  std::string path = TestTmpFile("no_busy_timeout.sqlite");
  ASSERT_OK_AND_ASSIGN(Connection conn, ConnectionFactory{.path = path}.Open());
  ASSERT_OK_AND_ASSIGN(Statement * stmt, conn.Prepared("PRAGMA busy_timeout"));
  ASSERT_THAT(stmt->Step(), IsOkAndHolds(true));
  EXPECT_EQ(stmt->Column<int>(0), 0);
}

TEST(ConnectionTest, AWriterWhileAnotherHoldsTheLockFailsAtOnce) {
  std::string path = TestTmpFile("writer_busy.sqlite");
  ASSERT_OK_AND_ASSIGN(Connection a, ConnectionFactory{.path = path}.Open());
  ASSERT_THAT(a.Exec("CREATE TABLE t (id INTEGER PRIMARY KEY)"), IsOk());
  ASSERT_THAT(a.Exec("BEGIN IMMEDIATE"), IsOk());
  ASSERT_OK_AND_ASSIGN(Connection b, ConnectionFactory{.path = path}.Open());
  EXPECT_THAT(b.Exec("BEGIN IMMEDIATE"),
              StatusIs(absl::StatusCode::kUnavailable));
  ASSERT_THAT(a.Exec("ROLLBACK"), IsOk());
}

// Audit crash F9: a file-backed database that cannot run in WAL mode must
// not open. SQLite answers `PRAGMA journal_mode=WAL` with the mode it
// actually kept, not an error, when the VFS cannot provide WAL's shared
// memory -- here SQLite's own "unix-none" VFS (no locking, version-1 I/O
// methods without xShmMap) -- and in rollback-journal mode
// synchronous=NORMAL is not durable at commit.
TEST(ConnectionTest, FileBackedWithoutWalFailsToOpen) {
  std::string path = TestTmpFile("no_wal.sqlite");
  absl::StatusOr<Connection> conn =
      ConnectionFactory{.path = path, .vfs_name = "unix-none"}.Open();
  ASSERT_FALSE(conn.ok()) << "opened in a journal mode other than WAL";
  EXPECT_THAT(conn, StatusIs(absl::StatusCode::kFailedPrecondition,
                             testing::HasSubstr("journal_mode")));
}

// An in-memory database has no WAL ("memory") and still opens: the unit
// tests use them.
TEST(ConnectionTest, InMemoryDatabaseOpensWithoutWal) {
  ASSERT_OK_AND_ASSIGN(Connection conn, OpenMemory());
  ASSERT_OK_AND_ASSIGN(Statement * mode_stmt,
                       conn.Prepared("PRAGMA journal_mode"));
  ASSERT_THAT(mode_stmt->Step(), IsOkAndHolds(true));
  EXPECT_EQ(mode_stmt->Column<std::string>(0), "memory");
}

// Regression test for main.cc's shutdown path, which relies on Checkpoint()
// to leave nothing in the WAL for the next startup to replay.
TEST(ConnectionTest, CheckpointTruncatesWal) {
  std::string path = TestTmpFile("checkpoint.sqlite");
  ASSERT_OK_AND_ASSIGN(Connection conn, ConnectionFactory{.path = path}.Open());
  ASSERT_THAT(conn.Exec("CREATE TABLE t (id INTEGER PRIMARY KEY)"), IsOk());
  ASSERT_THAT(conn.Exec("INSERT INTO t (id) VALUES (1)"), IsOk());

  std::string wal_path = absl::StrCat(path, "-wal");
  ASSERT_OK_AND_ASSIGN(struct stat before_stat,
                       BackingFstatat(DirFd::kCwd, wal_path));
  EXPECT_GT(before_stat.st_size, 0)
      << "expected a nonempty -wal file before checkpointing";

  ASSERT_THAT(conn.Checkpoint(), IsOk());

  ASSERT_OK_AND_ASSIGN(struct stat after_stat,
                       BackingFstatat(DirFd::kCwd, wal_path));
  EXPECT_EQ(after_stat.st_size, 0);

  // The data committed before the checkpoint must still be there.
  ASSERT_OK_AND_ASSIGN(Statement * select, conn.Prepared("SELECT id FROM t"));
  ASSERT_THAT(select->Step(), IsOkAndHolds(true));
  EXPECT_EQ(select->Column<int64_t>(0), 1);
}

// What a sync point asks before it makes the cache durable. Reads do not
// count; every commit does until a durable point, a kSync one included.
TEST(ConnectionTest, CommittedSinceDurableCountsCommitsOnly) {
  std::string path = TestTmpFile("committed_since_durable.sqlite");
  ASSERT_OK_AND_ASSIGN(Connection conn, ConnectionFactory{.path = path}.Open());
  EXPECT_THAT(conn.CommittedSinceDurable(), IsOkAndHolds(false))
      << "just opened";
  ASSERT_THAT(conn.Exec("CREATE TABLE t (id INTEGER PRIMARY KEY)"), IsOk());
  EXPECT_THAT(conn.CommittedSinceDurable(), IsOkAndHolds(true));
  ASSERT_THAT(conn.MakeDurable(), IsOk());
  EXPECT_THAT(conn.CommittedSinceDurable(), IsOkAndHolds(false))
      << "after a durable point";
  ASSERT_THAT(conn.Exec("SELECT count(*) FROM t"), IsOk());
  EXPECT_THAT(conn.CommittedSinceDurable(), IsOkAndHolds(false))
      << "after a read";
  ASSERT_THAT(
      conn.Transaction([&] { return conn.Exec("INSERT INTO t VALUES (1)"); },
                       Durability::kSync),
      IsOk());
  EXPECT_THAT(conn.CommittedSinceDurable(), IsOkAndHolds(true))
      << "after a kSync commit";
}

// An in-memory database has no WAL to make durable.
TEST(ConnectionTest, MakeDurableRefusesAnInMemoryDatabase) {
  ASSERT_OK_AND_ASSIGN(Connection conn, OpenMemory());
  ASSERT_THAT(conn.Exec("CREATE TABLE t (id INTEGER PRIMARY KEY)"), IsOk());
  EXPECT_THAT(conn.MakeDurable(), StatusIs(absl::StatusCode::kInternal));
  EXPECT_THAT(conn.CommittedSinceDurable(), IsOkAndHolds(true));
}

// A moved connection keeps its last durable point.
TEST(ConnectionTest, CommittedSinceDurableFollowsAMove) {
  std::string path = TestTmpFile("durable_move.sqlite");
  ASSERT_OK_AND_ASSIGN(Connection conn, ConnectionFactory{.path = path}.Open());
  ASSERT_THAT(conn.Exec("CREATE TABLE t (id INTEGER PRIMARY KEY)"), IsOk());
  ASSERT_THAT(conn.MakeDurable(), IsOk());
  Connection moved = std::move(conn);
  EXPECT_THAT(moved.CommittedSinceDurable(), IsOkAndHolds(false));
}

// The statements a connection steps.
class StepLog final : public ProtocolEvents {
 public:
  void SqliteStep(std::string_view sql) override { steps_.emplace_back(sql); }
  const std::vector<std::string> &steps() const { return steps_; }

 private:
  std::vector<std::string> steps_ = {};
};

// The observer hears statements prepared before it was set, in the cache and
// outside it, and after the connection moved, until it is taken away.
TEST(ConnectionTest, TheObserverHearsStatementsPreparedBeforeIt) {
  constexpr std::string_view kCached = "SELECT 1";
  constexpr std::string_view kOutside = "SELECT 2";
  ASSERT_OK_AND_ASSIGN(Connection conn, OpenMemory());
  ASSERT_OK_AND_ASSIGN(Statement outside, Statement::Prepare(conn, kOutside));
  ASSERT_OK_AND_ASSIGN(Statement * cached, conn.Prepared(kCached));
  StepLog log;
  conn.set_observer(&log);
  EXPECT_THAT(cached->Step(), IsOkAndHolds(true));
  EXPECT_THAT(outside.Step(), IsOkAndHolds(true));
  Connection moved = std::move(conn);
  EXPECT_THAT(cached->Step(), IsOkAndHolds(false));
  EXPECT_THAT(log.steps(), ElementsAre(kCached, kOutside, kCached));
  moved.set_observer(nullptr);
  EXPECT_THAT(outside.Step(), IsOkAndHolds(false));
  EXPECT_THAT(log.steps(), SizeIs(3));
}

// LeaveWalAsFound keeps a log that a crash left through a Close, and ends with
// the connection's own Checkpoint: what it writes then is copied and the log
// goes at the close, as for any connection.
TEST(ConnectionTest, TheLogFoundStaysUntilTheFirstCheckpoint) {
  std::string path = TestTmpFile("found_log.sqlite");
  std::string wal_path = absl::StrCat(path, "-wal");
  ConnectionFactory factory{.path = path};
  {
    ASSERT_OK_AND_ASSIGN(Connection crashed, factory.Open());
    ASSERT_THAT(crashed.Exec("CREATE TABLE t (x INTEGER)"), IsOk());
    ASSERT_THAT(crashed.LeaveWalAsFound(), IsOk());
    ASSERT_THAT(crashed.Close(), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(struct stat left, BackingFstatat(DirFd::kCwd, wal_path));
  ASSERT_GT(left.st_size, 0);

  ASSERT_OK_AND_ASSIGN(Connection conn, factory.Open());
  ASSERT_THAT(conn.LeaveWalAsFound(), IsOk());
  ASSERT_THAT(conn.Checkpoint(), IsOk());
  ASSERT_THAT(conn.Exec("INSERT INTO t VALUES (1)"), IsOk());
  ASSERT_THAT(conn.Close(), IsOk());
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, wal_path),
              StatusIs(absl::StatusCode::kNotFound));
}

// The only user of a database makes no -shm file, writes and checkpoints
// without one, finds what a crash left in the log, and shuts others out until
// its close.
TEST(ConnectionTest, TheOnlyUserMakesNoShmFile) {
  std::string path = TestTmpFile("only_user.sqlite");
  std::string shm_path = absl::StrCat(path, "-shm");
  ConnectionFactory factory = {.path = path, .only_user = true};
  ConnectionFactory another = {.path = path};
  {
    ASSERT_OK_AND_ASSIGN(Connection crashed, factory.Open());
    ASSERT_THAT(crashed.Exec("CREATE TABLE t (x INTEGER)"), IsOk());
    ASSERT_THAT(crashed.LeaveWalAsFound(), IsOk());
    ASSERT_THAT(crashed.Close(), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(Connection conn, factory.Open());
  ASSERT_THAT(conn.Exec("INSERT INTO t VALUES (1)"), IsOk());
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, shm_path),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(another.Open(), StatusIs(absl::StatusCode::kUnavailable,
                                       HasSubstr("database is locked")));
  ASSERT_THAT(conn.Checkpoint(), IsOk());
  ASSERT_THAT(conn.Close(), IsOk());
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, shm_path),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(another.Open(), IsOk());
}

// A -shm file that an older dcfs left at a crash, whatever is in it, misleads
// neither the only user, which leaves it, nor a later connection that uses it.
TEST(ConnectionTest, AnOldShmFileMisleadsNobody) {
  std::string path = TestTmpFile("old_shm.sqlite");
  std::string shm_path = absl::StrCat(path, "-shm");
  ConnectionFactory only = {.path = path, .only_user = true};
  ConnectionFactory normal = {.path = path};
  auto expect_rows = [](Connection &conn, int64_t rows) {
    ASSERT_OK_AND_ASSIGN(Statement count,
                         Statement::Prepare(conn, "SELECT count(*) FROM t"));
    ASSERT_THAT(count.Step(), IsOkAndHolds(true));
    EXPECT_EQ(count.Column<int64_t>(0), rows);
  };
  auto leave = [&](Connection &conn) {
    ASSERT_THAT(conn.Exec("INSERT INTO t VALUES (1)"), IsOk());
    ASSERT_THAT(conn.LeaveWalAsFound(), IsOk());
    ASSERT_THAT(conn.Close(), IsOk());
    ASSERT_THAT(WriteStringToFile(shm_path, std::string(32768, 'x')), IsOk());
  };
  {
    ASSERT_OK_AND_ASSIGN(Connection older, normal.Open());
    ASSERT_THAT(older.Exec("CREATE TABLE t (x INTEGER)"), IsOk());
    ASSERT_NO_FATAL_FAILURE(leave(older));
  }
  {
    ASSERT_OK_AND_ASSIGN(Connection conn, only.Open());
    ASSERT_NO_FATAL_FAILURE(expect_rows(conn, 1));
    ASSERT_NO_FATAL_FAILURE(leave(conn));
  }
  ASSERT_OK_AND_ASSIGN(Connection later, normal.Open());
  ASSERT_NO_FATAL_FAILURE(expect_rows(later, 2));
}

// A look reads what a crash left in the log, and changes neither file.
TEST(ConnectionTest, ALookChangesNothing) {
  std::string path = TestTmpFile("only_look.sqlite");
  std::vector<std::string> files = {path, absl::StrCat(path, "-wal")};
  ConnectionFactory look = {
      .path = path, .flags = SQLITE_OPEN_READWRITE, .only_look = true};
  {
    ConnectionFactory only = {.path = path, .only_user = true};
    ASSERT_OK_AND_ASSIGN(Connection crashed, only.Open());
    ASSERT_THAT(crashed.Exec("CREATE TABLE t (x INTEGER)"), IsOk());
    ASSERT_THAT(crashed.LeaveWalAsFound(), IsOk());
    ASSERT_THAT(crashed.Close(), IsOk());
  }
  std::vector<std::string> before;
  for (const std::string &file : files) {
    ASSERT_OK_AND_ASSIGN(before.emplace_back(), ReadFileToString(file));
  }
  {
    ASSERT_OK_AND_ASSIGN(Connection conn, look.Open());
    EXPECT_THAT(conn.Exec("SELECT x FROM t"), IsOk());
    EXPECT_THAT(conn.Exec("INSERT INTO t VALUES (1)"), Not(IsOk()));
    EXPECT_THAT(BackingFstatat(DirFd::kCwd, absl::StrCat(path, "-shm")),
                StatusIs(absl::StatusCode::kNotFound));
    ASSERT_THAT(conn.Close(), IsOk());
  }
  for (size_t i = 0; i < files.size(); ++i) {
    EXPECT_THAT(ReadFileToString(files[i]), IsOkAndHolds(before[i]));
  }
}

// Nor does it put a database of another journal mode in WAL mode.
TEST(ConnectionTest, ALookRefusesAnotherJournalMode) {
  std::string path = TestTmpFile("only_look_delete.sqlite");
  {
    ASSERT_OK_AND_ASSIGN(Connection conn,
                         ConnectionFactory{.path = path}.Open());
    ASSERT_THAT(conn.Exec("CREATE TABLE t (x INTEGER)"), IsOk());
    ASSERT_THAT(conn.Exec("PRAGMA journal_mode=DELETE"), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::string before, ReadFileToString(path));
  ConnectionFactory look = {
      .path = path, .flags = SQLITE_OPEN_READWRITE, .only_look = true};
  EXPECT_THAT(look.Open(), StatusIs(absl::StatusCode::kFailedPrecondition,
                                    HasSubstr("in WAL mode")));
  EXPECT_THAT(ReadFileToString(path), IsOkAndHolds(before));
}

TEST(ConnectionTest, CheckpointWithReaderIsUnavailable) {
  std::string path = TestTmpFile("checkpoint_reader.sqlite");
  ASSERT_OK_AND_ASSIGN(Connection conn, ConnectionFactory{.path = path}.Open());
  ASSERT_THAT(conn.Exec("CREATE TABLE t (id INTEGER PRIMARY KEY)"), IsOk());
  ASSERT_THAT(conn.Exec("INSERT INTO t (id) VALUES (1)"), IsOk());

  ASSERT_OK_AND_ASSIGN(Connection reader,
                       ConnectionFactory{.path = path}.Open());
  ASSERT_THAT(reader.Exec("BEGIN"), IsOk());
  ASSERT_THAT(reader.Exec("SELECT count(*) FROM t"), IsOk());

  EXPECT_THAT(conn.Checkpoint(), StatusIs(absl::StatusCode::kUnavailable));

  ASSERT_THAT(reader.Exec("ROLLBACK"), IsOk());
}

TEST(ConnectionTest, CheckpointOnInMemoryDatabaseIsANoOp) {
  ASSERT_OK_AND_ASSIGN(Connection conn, OpenMemory());
  ASSERT_THAT(conn.Exec("CREATE TABLE t (id INTEGER PRIMARY KEY)"), IsOk());
  EXPECT_THAT(conn.Checkpoint(), IsOk());
}

// Fixture with a single table with one column per Bind/Column overload this
// wrapper supports.
class StatementTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(conn_, OpenMemory());
    ASSERT_THAT(conn_.Exec("CREATE TABLE t ("
                           "  id INTEGER PRIMARY KEY,"
                           "  i64 INTEGER,"
                           "  i32 INTEGER,"
                           "  u64 INTEGER,"
                           "  dbl REAL,"
                           "  boolean INTEGER,"
                           "  text TEXT,"
                           "  blob BLOB,"
                           "  opt_text TEXT,"
                           "  opt_blob BLOB"
                           ")"),
                IsOk());
  }

  Connection conn_;
};

TEST_F(StatementTest, BindAndColumnRoundTripEveryOverload) {
  ASSERT_OK_AND_ASSIGN(
      Statement * insert,
      conn_.Prepared(
          "INSERT INTO t "
          "(id, i64, i32, u64, dbl, boolean, text, blob, opt_text, opt_blob) "
          "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"));

  constexpr uint64_t kHighBit = uint64_t{1} << 63;
  const std::vector<uint8_t> kBlobBytes = {0xDE, 0xAD, 0xBE, 0xEF};

  ASSERT_THAT(insert->Bind(1, int64_t{42}), IsOk());
  ASSERT_THAT(insert->Bind(2, int64_t{-7}), IsOk());
  ASSERT_THAT(insert->Bind(3, int{123}), IsOk());
  ASSERT_THAT(insert->Bind(4, kHighBit), IsOk());
  ASSERT_THAT(insert->Bind(5, 3.5), IsOk());
  ASSERT_THAT(insert->Bind(6, true), IsOk());
  ASSERT_THAT(insert->Bind(7, std::string_view("hello")), IsOk());
  ASSERT_THAT(insert->Bind(8, std::span<const uint8_t>(kBlobBytes)), IsOk());
  ASSERT_THAT(insert->Bind(9, std::optional<std::string_view>("present")),
              IsOk());
  ASSERT_THAT(
      insert->Bind(10, std::optional<std::span<const uint8_t>>(std::nullopt)),
      IsOk());
  ASSERT_THAT(insert->ExecuteOnce(), IsOk());

  EXPECT_EQ(conn_.LastInsertRowId(), 42);
  EXPECT_EQ(conn_.Changes(), 1);

  ASSERT_OK_AND_ASSIGN(
      Statement * select,
      conn_.Prepared(
          "SELECT id, i64, i32, u64, dbl, boolean, text, blob, opt_text, "
          "opt_blob FROM t WHERE id = ?"));
  ASSERT_THAT(select->Bind(1, int64_t{42}), IsOk());
  ASSERT_THAT(select->Step(), IsOkAndHolds(true));

  EXPECT_EQ(select->Column<int64_t>(0), 42);
  EXPECT_EQ(select->Column<int64_t>(1), -7);
  EXPECT_EQ(select->Column<int>(2), 123);
  EXPECT_EQ(select->Column<uint64_t>(3), kHighBit);
  EXPECT_EQ(select->Column<double>(4), 3.5);
  EXPECT_THAT(select->ColumnInRange<bool>(5), IsOkAndHolds(true));
  EXPECT_EQ(select->Column<std::string>(6), "hello");
  EXPECT_EQ(select->Column<std::string_view>(6), "hello");
  EXPECT_THAT(select->Column<std::vector<uint8_t>>(7),
              ElementsAre(0xDE, 0xAD, 0xBE, 0xEF));

  EXPECT_FALSE(select->ColumnIsNull(6));
  EXPECT_TRUE(select->ColumnIsNull(9));

  // The places of the last two columns.
  constexpr int kOptText = 8;
  constexpr int kOptBlob = 9;
  auto opt_text = select->Column<std::optional<std::string>>(kOptText);
  ASSERT_TRUE(opt_text.has_value());
  EXPECT_EQ(*opt_text, "present");

  auto opt_blob = select->Column<std::optional<std::vector<uint8_t>>>(kOptBlob);
  EXPECT_FALSE(opt_blob.has_value());

  ASSERT_THAT(select->Step(), IsOkAndHolds(false));
}

TEST_F(StatementTest, EmptyTextIsNotNull) {
  ASSERT_OK_AND_ASSIGN(
      Statement * insert,
      conn_.Prepared("INSERT INTO t (id, text) VALUES (1, ?)"));
  ASSERT_THAT(insert->Bind(1, std::string_view()), IsOk());
  ASSERT_THAT(insert->ExecuteOnce(), IsOk());

  ASSERT_OK_AND_ASSIGN(Statement * select,
                       conn_.Prepared("SELECT text FROM t WHERE id = 1"));
  ASSERT_THAT(select->Step(), IsOkAndHolds(true));
  EXPECT_FALSE(select->ColumnIsNull(0));
  EXPECT_EQ(select->Column<std::string>(0), "");
}

TEST_F(StatementTest, ZeroLengthBlobIsNotNull) {
  ASSERT_OK_AND_ASSIGN(
      Statement * insert,
      conn_.Prepared("INSERT INTO t (id, blob, opt_blob) VALUES (1, ?, ?)"));
  ASSERT_THAT(insert->Bind(1, std::span<const uint8_t>()), IsOk());
  ASSERT_THAT(insert->Bind(2, std::nullopt), IsOk());
  ASSERT_THAT(insert->ExecuteOnce(), IsOk());

  ASSERT_OK_AND_ASSIGN(
      Statement * select,
      conn_.Prepared("SELECT blob, opt_blob FROM t WHERE id = 1"));
  ASSERT_THAT(select->Step(), IsOkAndHolds(true));

  EXPECT_FALSE(select->ColumnIsNull(0));
  EXPECT_THAT(select->Column<std::vector<uint8_t>>(0), IsEmpty());

  auto opt_blob = select->Column<std::optional<std::vector<uint8_t>>>(1);
  EXPECT_FALSE(opt_blob.has_value());
}

TEST_F(StatementTest, PreparedReturnsSameCachedStatementResetAndUnbound) {
  ASSERT_OK_AND_ASSIGN(Statement * first, conn_.Prepared("SELECT ? AS x"));
  sqlite3_stmt *raw_first = first->Get();
  ASSERT_THAT(first->Bind(1, int64_t{99}), IsOk());
  ASSERT_THAT(first->Step(), IsOkAndHolds(true));
  EXPECT_EQ(first->Column<int64_t>(0), 99);

  // Re-requesting the same SQL text returns the same underlying statement,
  // reset and with bindings cleared.
  ASSERT_OK_AND_ASSIGN(Statement * second, conn_.Prepared("SELECT ? AS x"));
  EXPECT_EQ(second->Get(), raw_first);

  // Unbound parameter reads back as NULL now.
  ASSERT_THAT(second->Step(), IsOkAndHolds(true));
  EXPECT_TRUE(second->ColumnIsNull(0));
  ASSERT_THAT(second->Step(), IsOkAndHolds(false));
}

TEST_F(StatementTest, PrepareRefusesASecondStatement) {
  EXPECT_THAT(Statement::Prepare(conn_, "SELECT 1; SELECT 2"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(StatementTest, ForEachRowVisitsAllRowsInOrderAndStopsOnError) {
  ASSERT_THAT(conn_.Exec("INSERT INTO t (id) VALUES (1), (2), (3)"), IsOk());

  ASSERT_OK_AND_ASSIGN(Statement * select,
                       conn_.Prepared("SELECT id FROM t ORDER BY id"));
  std::vector<int64_t> seen;
  absl::Status st = select->ForEachRow([&](Statement &s) -> absl::Status {
    seen.push_back(s.Column<int64_t>(0));
    return absl::OkStatus();
  });
  ASSERT_THAT(st, IsOk());
  EXPECT_THAT(seen, ElementsAre(1, 2, 3));

  ASSERT_OK_AND_ASSIGN(Statement * select2,
                       conn_.Prepared("SELECT id FROM t ORDER BY id"));
  std::vector<int64_t> seen2;
  absl::Status stop_status =
      select2->ForEachRow([&](Statement &s) -> absl::Status {
        seen2.push_back(s.Column<int64_t>(0));
        if (seen2.size() == 2) return absl::InternalError("stop here");
        return absl::OkStatus();
      });
  EXPECT_THAT(stop_status, StatusIs(absl::StatusCode::kInternal));
  EXPECT_THAT(seen2, ElementsAre(1, 2));
}

TEST_F(StatementTest, UniqueViolationMapsToAlreadyExists) {
  ASSERT_THAT(conn_.Exec("INSERT INTO t (id) VALUES (1)"), IsOk());
  ASSERT_OK_AND_ASSIGN(Statement * insert,
                       conn_.Prepared("INSERT INTO t (id) VALUES (1)"));
  absl::StatusOr<bool> result = insert->Step();
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.status().code(), absl::StatusCode::kAlreadyExists);

  ASSERT_OK_AND_ASSIGN(int code, GetSqliteCodeFromStatus(result.status()));
  EXPECT_EQ(code, SQLITE_CONSTRAINT_PRIMARYKEY);
}

// Turns on the VLOG(3) of sqlite.cc (Statement::Step logs at that level) while
// it lives, whichever way the test returns.
class VerboseSqliteLogging {
 public:
  VerboseSqliteLogging() : old_level_(absl::SetVLogLevel("sqlite", kLevel)) {}
  VerboseSqliteLogging(const VerboseSqliteLogging &) = delete;
  VerboseSqliteLogging &operator=(const VerboseSqliteLogging &) = delete;
  VerboseSqliteLogging(VerboseSqliteLogging &&) = delete;
  VerboseSqliteLogging &operator=(VerboseSqliteLogging &&) = delete;
  ~VerboseSqliteLogging() { absl::SetVLogLevel("sqlite", old_level_); }

 private:
  static constexpr int kLevel = 3;
  int old_level_;
};

// Collects the text of every log line while it lives (RAII, so the sink is
// removed whichever way the test returns). absl::LogSink::Send is the hook
// and absl::AddLogSink / RemoveLogSink register it (absl/log/log_sink.h,
// absl/log/log_sink_registry.h; the same use as ErrorLinesTo in
// startup_channel_fault_test.cc).
class LogLines : public absl::LogSink {
 public:
  LogLines() { absl::AddLogSink(this); }
  LogLines(const LogLines &) = delete;
  LogLines &operator=(const LogLines &) = delete;
  LogLines(LogLines &&) = delete;
  LogLines &operator=(LogLines &&) = delete;
  ~LogLines() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    lines.emplace_back(entry.text_message());
  }

  std::vector<std::string> lines;
};

// VLOG(3) in Statement::Step names the result: "row", "done", or sqlite's own
// words for the error. The "sqlite3_step: ->" lines are what the step of each
// kind logged.
TEST_F(StatementTest, VerboseLoggingNamesTheResultOfEachStep) {
  VerboseSqliteLogging verbose;
  ASSERT_THAT(conn_.Exec("INSERT INTO t (id) VALUES (1)"), IsOk());
  ASSERT_OK_AND_ASSIGN(Statement * select, conn_.Prepared("SELECT id FROM t"));
  LogLines log;
  EXPECT_THAT(select->Step(), IsOkAndHolds(true));
  EXPECT_THAT(select->Step(), IsOkAndHolds(false));
  EXPECT_THAT(conn_.Exec("INSERT INTO t (id) VALUES (1)"),
              StatusIs(absl::StatusCode::kAlreadyExists));
  std::vector<std::string> results;
  for (const std::string &line : log.lines) {
    if (absl::StartsWith(line, "sqlite3_step: -> ")) results.push_back(line);
  }
  // The error is sqlite3_errstr of what sqlite3_step returned for the failed
  // INSERT: the primary code SQLITE_CONSTRAINT, as the connection does not
  // enable extended result codes for sqlite3_step's return value (sqlite.cc
  // reads the extended code with sqlite3_extended_errcode afterwards). Exec
  // steps the statement, so the line is the third.
  EXPECT_THAT(results, ::testing::ElementsAre(
                           "sqlite3_step: -> row", "sqlite3_step: -> done",
                           absl::StrCat("sqlite3_step: -> ",
                                        sqlite3_errstr(SQLITE_CONSTRAINT))));
}

// A failure of the cache database's own storage reaches the kernel as EIO
// (step 11.1b): the status keeps its code (UNAVAILABLE, which callers that
// retry on BUSY and LOCKED see as before) and carries an errno, so that
// StatusToErrno does not answer EAGAIN, which tells a caller to retry what
// will not succeed.
TEST(StorageErrorTest, EveryIoErrorCodeIsEio) {
  for (int code :
       {SQLITE_IOERR, SQLITE_IOERR_READ, SQLITE_IOERR_SHORT_READ,
        SQLITE_IOERR_WRITE, SQLITE_IOERR_FSYNC, SQLITE_IOERR_DIR_FSYNC,
        SQLITE_IOERR_TRUNCATE, SQLITE_IOERR_NOMEM, SQLITE_IOERR_DELETE}) {
    absl::Status status = Sqlite3ErrorCodeToStatus(code);
    EXPECT_EQ(StatusToErrno(status), EIO) << sqlite3_errstr(code);
    EXPECT_EQ(status.code(), absl::StatusCode::kUnavailable);
    ASSERT_OK_AND_ASSIGN(int kept, GetSqliteCodeFromStatus(status));
    EXPECT_EQ(kept, code) << "the extended code stays in its payload";
  }
}

// Too little memory says nothing of the database, and nothing of a disk: the
// kernel gets ENOMEM, not RESOURCE_EXHAUSTED's own ENOSPC.
TEST(StorageErrorTest, TooLittleMemoryIsEnomem) {
  ASSERT_OK_AND_ASSIGN(Connection conn, OpenMemory());
  sqlite3_hard_heap_limit64(1);
  absl::Status status = conn.Exec("CREATE TABLE t (id INTEGER PRIMARY KEY)");
  sqlite3_hard_heap_limit64(0);
  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted) << status;
  EXPECT_EQ(StatusToErrno(status), ENOMEM);
  EXPECT_FALSE(IsStorageFailure(status));
}

TEST(StorageErrorTest, OnlyCorruptAndNotADatabaseSayCorrupt) {
  for (int code : {SQLITE_CORRUPT, SQLITE_CORRUPT_INDEX, SQLITE_NOTADB}) {
    EXPECT_TRUE(SaysCorrupt(Sqlite3ErrorCodeToStatus(code))) << code;
  }
  for (int code : {SQLITE_ERROR, SQLITE_IOERR_READ, SQLITE_NOMEM}) {
    EXPECT_FALSE(SaysCorrupt(Sqlite3ErrorCodeToStatus(code))) << code;
  }
  EXPECT_FALSE(SaysCorrupt(absl::InternalError("not from sqlite")));
}

TEST(StorageErrorTest, OnlyBusyAndLockedSayLocked) {
  for (int code : {SQLITE_BUSY, SQLITE_BUSY_SNAPSHOT, SQLITE_LOCKED}) {
    EXPECT_TRUE(SaysLocked(Sqlite3ErrorCodeToStatus(code))) << code;
  }
  EXPECT_FALSE(SaysLocked(Sqlite3ErrorCodeToStatus(SQLITE_IOERR_READ)));
  EXPECT_FALSE(SaysLocked(absl::UnavailableError("not from sqlite")));
}

TEST(StorageErrorTest, AReadOnlyDatabaseIsEioToo) {
  // SQLITE_READONLY is what a database on a filesystem that went read-only
  // (an aborted journal) answers a write with; the user's own filesystem is
  // not read-only, so EROFS would mislead.
  ASSERT_OK_AND_ASSIGN(Connection conn, OpenMemory());
  ASSERT_THAT(conn.Exec("CREATE TABLE t (id INTEGER PRIMARY KEY)"), IsOk());
  ASSERT_THAT(conn.Exec("PRAGMA query_only=ON"), IsOk());
  absl::Status status = conn.Exec("INSERT INTO t (id) VALUES (1)");
  ASSERT_FALSE(status.ok());
  ASSERT_OK_AND_ASSIGN(int code, GetSqliteCodeFromStatus(status));
  EXPECT_EQ(code & 0xFF, SQLITE_READONLY);
  EXPECT_EQ(StatusToErrno(status), EIO);
}

// SQLite's unix VFS reports a read that fails with EIO as a corrupt
// database (SQLITE_IOERR_CORRUPTFS, which the statement returns as
// SQLITE_CORRUPT), so a corrupt database is the cache disk's EIO too: the
// two cannot be told apart.
TEST(StorageErrorTest, ACorruptDatabaseIsEio) {
  absl::Status status = Sqlite3ErrorCodeToStatus(SQLITE_CORRUPT);
  EXPECT_EQ(StatusToErrno(status), EIO);
}

TEST(StorageErrorTest, IsStorageFailureNamesTheCodesThatAreEio) {
  // A matcher, so that a failure prints the status.
  auto storage_failure = ::testing::Truly(
      [](const absl::Status &status) { return IsStorageFailure(status); });
  for (int code : {SQLITE_IOERR_READ, SQLITE_IOERR_WRITE, SQLITE_READONLY,
                   SQLITE_CORRUPT}) {
    EXPECT_THAT(Sqlite3ErrorCodeToStatus(code), storage_failure);
  }
  for (int code : {SQLITE_BUSY, SQLITE_FULL, SQLITE_CONSTRAINT_UNIQUE}) {
    EXPECT_THAT(Sqlite3ErrorCodeToStatus(code),
                ::testing::Not(storage_failure));
  }
  EXPECT_THAT(absl::OkStatus(), ::testing::Not(storage_failure));
  EXPECT_THAT(ErrnoToStatus(EIO, "not from sqlite"),
              ::testing::Not(storage_failure));
}

// What is not a storage failure keeps its errno-free code table answer.
TEST(StorageErrorTest, OtherCodesAreUnchanged) {
  EXPECT_EQ(StatusToErrno(Sqlite3ErrorCodeToStatus(SQLITE_BUSY)), EAGAIN);
  EXPECT_EQ(StatusToErrno(Sqlite3ErrorCodeToStatus(SQLITE_LOCKED)), EAGAIN);
  EXPECT_EQ(StatusToErrno(Sqlite3ErrorCodeToStatus(SQLITE_FULL)), ENOSPC);
  EXPECT_EQ(StatusToErrno(Sqlite3ErrorCodeToStatus(SQLITE_CONSTRAINT_UNIQUE)),
            EEXIST);
}

// The code table for the primary codes the tests above leave out; an
// extended code is mapped by its low byte
// (https://www.sqlite.org/rescode.html).
TEST(StorageErrorTest, CanonicalCodeOfEachPrimaryCode) {
  const std::vector<std::pair<int, absl::StatusCode>> table = {
      {SQLITE_OK, absl::StatusCode::kOk},
      {SQLITE_ROW, absl::StatusCode::kOk},
      {SQLITE_DONE, absl::StatusCode::kOk},
      {SQLITE_NOTFOUND, absl::StatusCode::kNotFound},
      {SQLITE_MISUSE, absl::StatusCode::kInternal},
      {SQLITE_RANGE, absl::StatusCode::kInvalidArgument},
      {SQLITE_MISMATCH, absl::StatusCode::kInvalidArgument},
      {SQLITE_CANTOPEN, absl::StatusCode::kUnavailable},
      {SQLITE_CANTOPEN_ISDIR, absl::StatusCode::kUnavailable},
      {SQLITE_CONSTRAINT_NOTNULL, absl::StatusCode::kFailedPrecondition},
      {SQLITE_CORRUPT, absl::StatusCode::kInternal},
  };
  for (const auto &[code, canonical] : table) {
    EXPECT_EQ(Sqlite3ErrorCodeToCanonical(code), canonical)
        << sqlite3_errstr(code);
  }
}

TEST(StorageErrorTest, AStatusNotFromSqliteHasNoCode) {
  EXPECT_THAT(GetSqliteCodeFromStatus(absl::InternalError("not from sqlite")),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(StorageErrorTest, ASqlitePayloadThatIsNotANumberIsInternal) {
  absl::Status status = absl::InternalError("from somewhere else");
  status.SetPayload(kSqliteTypeUrl, absl::Cord("not a code"));
  EXPECT_THAT(GetSqliteCodeFromStatus(status),
              StatusIs(absl::StatusCode::kInternal,
                       testing::HasSubstr("Malformed sqlite status payload")));
  EXPECT_FALSE(IsStorageFailure(status));
}

// sqlite3_close refuses a handle something still references, here a backup
// in progress (not one of our cached statements, which Close finalizes). The
// handle stays usable and a later Close, once the backup is finished, works.
TEST(ConnectionTest, CloseFailsWhileABackupStillReferencesTheHandle) {
  ASSERT_OK_AND_ASSIGN(Connection source, OpenMemory());
  ASSERT_OK_AND_ASSIGN(Connection destination, OpenMemory());
  ASSERT_THAT(source.Exec("CREATE TABLE t (id INTEGER)"), IsOk());
  sqlite3_backup *backup =
      sqlite3_backup_init(destination.Get(), "main", source.Get(), "main");
  ASSERT_NE(backup, nullptr);
  EXPECT_THAT(source.Close(), StatusIs(absl::StatusCode::kUnavailable));
  EXPECT_THAT(source.Exec("INSERT INTO t (id) VALUES (1)"), IsOk());
  ASSERT_EQ(sqlite3_backup_finish(backup), SQLITE_OK);
  EXPECT_THAT(source.Close(), IsOk());
  EXPECT_THAT(destination.Close(), IsOk());
}

TEST(ExecScriptTest, RunsMultipleStatementsAndSkipsCommentSemicolons) {
  ASSERT_OK_AND_ASSIGN(Connection conn, OpenMemory());

  ASSERT_THAT(conn.ExecScript("-- comment; with semicolon\n"
                              "CREATE TABLE a(x); INSERT INTO a VALUES(1);"),
              IsOk());

  ASSERT_OK_AND_ASSIGN(Statement * select, conn.Prepared("SELECT x FROM a"));
  ASSERT_THAT(select->Step(), IsOkAndHolds(true));
  EXPECT_EQ(select->Column<int64_t>(0), 1);
  ASSERT_THAT(select->Step(), IsOkAndHolds(false));
}

TEST(ExecScriptTest, SyntaxErrorReturnsNonOk) {
  ASSERT_OK_AND_ASSIGN(Connection conn, OpenMemory());

  EXPECT_FALSE(conn.ExecScript("CREATE TABLE ;").ok());
}

class TransactionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(conn_, OpenMemory());
    ASSERT_THAT(conn_.Exec("CREATE TABLE t (id INTEGER PRIMARY KEY)"), IsOk());
  }

  absl::StatusOr<int64_t> RowCount() {
    ASSIGN_OR_RETURN(Statement * stmt,
                     conn_.Prepared("SELECT COUNT(*) FROM t"));
    ASSIGN_OR_RETURN(bool has_row, stmt->Step());
    RET_CHECK(has_row);
    int64_t count = stmt->Column<int64_t>(0);
    RETURN_IF_ERROR(stmt->Reset());
    return count;
  }

  bool RowExists(int64_t id) {
    absl::StatusOr<Statement *> stmt =
        conn_.Prepared("SELECT 1 FROM t WHERE id = ?");
    if (!stmt.ok()) return false;
    if (!(*stmt)->Bind(1, id).ok()) return false;
    absl::StatusOr<bool> has_row = (*stmt)->Step();
    bool exists = has_row.ok() && *has_row;
    (*stmt)->Reset().IgnoreError();
    return exists;
  }

  Connection conn_;
};

TEST_F(TransactionTest, CommitsOnOk) {
  EXPECT_FALSE(conn_.InTransaction());
  absl::Status st = conn_.Transaction([&]() -> absl::Status {
    EXPECT_TRUE(conn_.InTransaction());
    return conn_.Exec("INSERT INTO t (id) VALUES (1)");
  });
  ASSERT_THAT(st, IsOk());
  EXPECT_FALSE(conn_.InTransaction());
  EXPECT_TRUE(RowExists(1));
  EXPECT_THAT(RowCount(), IsOkAndHolds(1));
}

TEST_F(TransactionTest, RollsBackOnErrorAndReturnsIt) {
  absl::Status st = conn_.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(conn_.Exec("INSERT INTO t (id) VALUES (1)"));
    return absl::InternalError("body failed");
  });
  EXPECT_THAT(st, StatusIs(absl::StatusCode::kInternal));
  EXPECT_FALSE(conn_.InTransaction());
  EXPECT_THAT(RowCount(), IsOkAndHolds(0));
}

TEST_F(TransactionTest, NestedInnerFailsOuterCommits) {
  absl::Status st = conn_.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(conn_.Exec("INSERT INTO t (id) VALUES (1)"));

    absl::Status inner = conn_.Transaction([&]() -> absl::Status {
      RETURN_IF_ERROR(conn_.Exec("INSERT INTO t (id) VALUES (2)"));
      return absl::InternalError("inner failed");
    });
    EXPECT_THAT(inner, StatusIs(absl::StatusCode::kInternal));

    return absl::OkStatus();
  });
  ASSERT_THAT(st, IsOk());
  EXPECT_TRUE(RowExists(1));
  EXPECT_FALSE(RowExists(2));
}

TEST_F(TransactionTest, NestedInnerSucceedsOuterFails) {
  absl::Status st = conn_.Transaction([&]() -> absl::Status {
    absl::Status inner = conn_.Transaction([&]() -> absl::Status {
      return conn_.Exec("INSERT INTO t (id) VALUES (2)");
    });
    EXPECT_THAT(inner, IsOk());
    EXPECT_TRUE(RowExists(2));

    return absl::InternalError("outer failed");
  });
  EXPECT_THAT(st, StatusIs(absl::StatusCode::kInternal));
  EXPECT_FALSE(RowExists(2));
  EXPECT_THAT(RowCount(), IsOkAndHolds(0));
}

absl::StatusOr<int> Synchronous(Connection &conn) {
  ASSIGN_OR_RETURN(Statement * stmt, conn.Prepared("PRAGMA synchronous"));
  ASSIGN_OR_RETURN(bool has_row, stmt->Step());
  RET_CHECK(has_row);
  int level = stmt->Column<int>(0);
  RETURN_IF_ERROR(stmt->Reset());
  return level;
}

// PRAGMA synchronous reports 1 for NORMAL and 2 for FULL. A file-backed
// database, so journal_mode really is WAL (the combination kSync exists
// for).
TEST(DurabilityTest, SyncTransactionRunsWithSynchronousFull) {
  std::string path = TestTmpFile("durability.sqlite");
  ASSERT_OK_AND_ASSIGN(Connection conn, ConnectionFactory{.path = path}.Open());
  ASSERT_THAT(conn.Exec("CREATE TABLE t (id INTEGER PRIMARY KEY)"), IsOk());
  EXPECT_THAT(Synchronous(conn), IsOkAndHolds(1));

  absl::StatusOr<int> inside;
  absl::StatusOr<int> nested;
  ASSERT_THAT(conn.Transaction(
                  [&]() -> absl::Status {
                    inside = Synchronous(conn);
                    RETURN_IF_ERROR(conn.Exec("INSERT INTO t (id) VALUES (1)"));
                    // A nested kSync inside a kSync transaction just nests.
                    return conn.Transaction(
                        [&]() -> absl::Status {
                          nested = Synchronous(conn);
                          return absl::OkStatus();
                        },
                        Durability::kSync);
                  },
                  Durability::kSync),
              IsOk());
  EXPECT_THAT(inside, IsOkAndHolds(2));
  EXPECT_THAT(nested, IsOkAndHolds(2));
  EXPECT_THAT(Synchronous(conn), IsOkAndHolds(1));

  // A plain transaction runs at the default, NORMAL.
  absl::StatusOr<int> plain;
  ASSERT_THAT(conn.Transaction([&]() -> absl::Status {
    plain = Synchronous(conn);
    return absl::OkStatus();
  }),
              IsOk());
  EXPECT_THAT(plain, IsOkAndHolds(1));

  // NORMAL is restored after a failed kSync transaction too.
  EXPECT_THAT(
      conn.Transaction(
          [&]() -> absl::Status { return absl::InternalError("body failed"); },
          Durability::kSync),
      StatusIs(absl::StatusCode::kInternal));
  EXPECT_FALSE(conn.InTransaction());
  EXPECT_THAT(Synchronous(conn), IsOkAndHolds(1));
}

TEST(DurabilityTest, SyncInsideNormalTransactionIsRejected) {
  ASSERT_OK_AND_ASSIGN(Connection conn, OpenMemory());
  absl::Status inner;
  ASSERT_THAT(conn.Transaction([&]() -> absl::Status {
    inner =
        conn.Transaction([] { return absl::OkStatus(); }, Durability::kSync);
    return absl::OkStatus();
  }),
              IsOk());
  EXPECT_THAT(inner, StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_FALSE(conn.InTransaction());
}

// Regression test for a failing COMMIT (as opposed to a failing body())
// leaving the transaction open. Two connections to the same file: B holds a
// read cursor open (a SHARED lock, in rollback-journal mode) while A runs a
// Transaction() that writes a row; A's BEGIN IMMEDIATE succeeds (RESERVED is
// compatible with B's SHARED), but its COMMIT needs an EXCLUSIVE lock, which
// B's SHARED lock blocks -- the connections have no busy timeout, so that
// COMMIT fails with SQLITE_BUSY immediately. WAL mode's readers don't block a
// writer's commit, so this needs the older rollback-journal mode instead.
TEST(TransactionUnwindTest, FailedCommitUnwindsAndConnectionStaysUsable) {
  std::string path = TestTmpFile("commit_busy.sqlite");

  ASSERT_OK_AND_ASSIGN(Connection a, ConnectionFactory{.path = path}.Open());
  ASSERT_THAT(a.Exec("PRAGMA journal_mode=DELETE"), IsOk());
  ASSERT_THAT(a.Exec("CREATE TABLE t (id INTEGER PRIMARY KEY)"), IsOk());
  ASSERT_THAT(a.Exec("INSERT INTO t (id) VALUES (1)"), IsOk());

  ASSERT_OK_AND_ASSIGN(Connection b, ConnectionFactory{.path = path}.Open());
  ASSERT_THAT(b.Exec("PRAGMA journal_mode=DELETE"), IsOk());

  // Leave a read cursor open on B, holding a SHARED lock on the file.
  ASSERT_OK_AND_ASSIGN(Statement * b_select, b.Prepared("SELECT id FROM t"));
  ASSERT_THAT(b_select->Step(), IsOkAndHolds(true));

  absl::Status txn_status = a.Transaction([&]() -> absl::Status {
    return a.Exec("INSERT INTO t (id) VALUES (2)");
  });
  EXPECT_THAT(txn_status, StatusIs(absl::StatusCode::kUnavailable));
  EXPECT_FALSE(a.InTransaction());

  // The failed COMMIT must have rolled back id=2 along with everything else.
  ASSERT_OK_AND_ASSIGN(Statement * count_stmt,
                       a.Prepared("SELECT COUNT(*) FROM t"));
  ASSERT_THAT(count_stmt->Step(), IsOkAndHolds(true));
  EXPECT_EQ(count_stmt->Column<int64_t>(0), 1);
  ASSERT_THAT(count_stmt->Reset(), IsOk());

  // Once B releases its lock, A must be fully usable again.
  ASSERT_THAT(b_select->Reset(), IsOk());
  absl::Status second_txn = a.Transaction([&]() -> absl::Status {
    return a.Exec("INSERT INTO t (id) VALUES (3)");
  });
  EXPECT_THAT(second_txn, IsOk());
  EXPECT_FALSE(a.InTransaction());
}

// The memory a test leaves SQLite, from none to enough, in steps.
constexpr int64_t kLimitStep = 256;
constexpr int64_t kEnough = 262144;

// A database with an empty table t whose connection has committed and never
// rolled back, and that holds as many statements as a daemon's: they have what
// SQLite sets aside for a connection (its lookaside), which no limit takes
// away.
absl::StatusOr<Connection> OpenWithoutLookaside() {
  ASSIGN_OR_RETURN(Connection conn, OpenMemory());
  RETURN_IF_ERROR(conn.Exec("CREATE TABLE t (id INTEGER PRIMARY KEY)"));
  RETURN_IF_ERROR(conn.Transaction([] { return absl::OkStatus(); }));
  constexpr int kStatements = 200;
  for (int i = 0; i < kStatements; ++i) {
    RETURN_IF_ERROR(conn.Prepared(absl::StrCat("SELECT ", i)).status());
  }
  return conn;
}

// A statement that SQLite refuses for want of memory leaves its transaction
// open, and one left open fails every later change, and shows every later read
// the half of it that was made. The ROLLBACK may be refused too: it is then
// made before the next statement. On a connection that never rolled anything
// back, for each amount of memory from none to enough.
TEST(TransactionUnwindTest, OneThatRunsOutOfMemoryIsRolledBack) {
  absl::Cleanup no_limit = [] { sqlite3_hard_heap_limit64(0); };
  int refused_in_the_body = 0;
  bool done = false;
  for (int64_t left = 0; left <= kEnough && !done; left += kLimitStep) {
    SCOPED_TRACE(absl::StrCat(left, " bytes left"));
    ASSERT_OK_AND_ASSIGN(Connection conn, OpenWithoutLookaside());
    sqlite3_hard_heap_limit64(sqlite3_memory_used() + left);
    absl::Status status = conn.Transaction([&]() -> absl::Status {
      RETURN_IF_ERROR(conn.Exec("INSERT INTO t (id) VALUES (1)"));
      return conn.Exec("INSERT INTO t (id) VALUES (2)");
    });
    sqlite3_hard_heap_limit64(0);
    done = status.ok();
    if (absl::StrContains(status.ToString(), "INSERT")) ++refused_in_the_body;
    int64_t kept = done ? 2 : 0;
    EXPECT_THAT(CountRows(conn), IsOkAndHolds(kept)) << status;
    ASSERT_FALSE(conn.InTransaction()) << status;
    EXPECT_THAT(conn.Transaction(
                    [&] { return conn.Exec("INSERT INTO t (id) VALUES (3)"); },
                    Durability::kSync),
                IsOk());
  }
  EXPECT_TRUE(done);
  EXPECT_GT(refused_in_the_body, 0);
}

// The same of one inside another, whose failure the outer one passes over: with
// the inner one's half not undone, the outer's COMMIT would keep it, and with
// both undone before the outer's next statement, that one alone would be kept.
// The inner one is undone alone, or both are.
TEST(TransactionUnwindTest, OneInsideAnotherIsUndoneOrBothAre) {
  constexpr int64_t kOuters = 2;
  constexpr int64_t kAll = 4;
  absl::Cleanup no_limit = [] { sqlite3_hard_heap_limit64(0); };
  int undone_alone = 0;
  int both_undone = 0;
  bool done = false;
  for (int64_t left = 0; left <= kEnough && !done; left += kLimitStep) {
    SCOPED_TRACE(absl::StrCat(left, " bytes left"));
    ASSERT_OK_AND_ASSIGN(Connection conn, OpenWithoutLookaside());
    absl::Status outer = conn.Transaction([&]() -> absl::Status {
      RETURN_IF_ERROR(conn.Exec("INSERT INTO t (id) VALUES (1)"));
      sqlite3_hard_heap_limit64(sqlite3_memory_used() + left);
      absl::Status inner = conn.Transaction([&]() -> absl::Status {
        RETURN_IF_ERROR(conn.Exec("INSERT INTO t (id) VALUES (2)"));
        return conn.Exec("INSERT INTO t (id) VALUES (3)");
      });
      sqlite3_hard_heap_limit64(0);
      LOG_IF(INFO, !inner.ok()) << "passed over: " << inner;
      return conn.Exec("INSERT INTO t (id) VALUES (4)");
    });
    ASSERT_OK_AND_ASSIGN(int64_t kept, CountRows(conn));
    ASSERT_FALSE(conn.InTransaction()) << outer;
    if (!outer.ok()) {
      EXPECT_EQ(kept, 0) << outer;
      ++both_undone;
      continue;
    }
    done = kept == kAll;
    if (done) continue;
    EXPECT_EQ(kept, kOuters);
    ++undone_alone;
  }
  EXPECT_TRUE(done);
  EXPECT_GT(undone_alone, 0);
  EXPECT_GT(both_undone, 0);
}

// Some failures SQLite answers by undoing the whole transaction. A body that
// passes over one, in a transaction inside it or not, has no later statement of
// it kept as a transaction of its own.
TEST(TransactionUnwindTest, OneThatSqliteUndidKeepsNoLaterStatement) {
  ASSERT_OK_AND_ASSIGN(Connection conn, OpenMemory());
  ASSERT_THAT(conn.Exec("CREATE TABLE t (id INTEGER PRIMARY KEY)"), IsOk());
  ASSERT_THAT(
      conn.Exec("CREATE TRIGGER undo BEFORE INSERT ON t WHEN NEW.id = 2 "
                "BEGIN SELECT RAISE(ROLLBACK, 'undone'); END"),
      IsOk());
  auto insert_2 = [&] { return conn.Exec("INSERT INTO t (id) VALUES (2)"); };
  for (bool inside : {false, true}) {
    SCOPED_TRACE(inside);
    absl::Status outer = conn.Transaction([&]() -> absl::Status {
      RETURN_IF_ERROR(conn.Exec("INSERT INTO t (id) VALUES (1)"));
      absl::Status undone = inside ? conn.Transaction(insert_2) : insert_2();
      EXPECT_THAT(undone, StatusIs(testing::_, HasSubstr("undone")));
      EXPECT_THAT(conn.Transaction([&] {
        return conn.Exec("INSERT INTO t (id) VALUES (3)");
      }),
                  Not(IsOk()));
      return absl::OkStatus();
    });
    EXPECT_THAT(outer, Not(IsOk()));
    EXPECT_THAT(CountRows(conn), IsOkAndHolds(0));
  }
  EXPECT_THAT(conn.Exec("INSERT INTO t (id) VALUES (3)"), IsOk());
}

// After a kSync one that could not be undone at once, no later commit fsyncs
// the WAL: each would wake a disk that sleeps, for nobody.
TEST(TransactionUnwindTest, ASyncOneLeavesNoLaterCommitAnFsync) {
  absl::Cleanup no_limit = [] { sqlite3_hard_heap_limit64(0); };
  bool done = false;
  for (int64_t left = 0; left <= kEnough && !done; left += kLimitStep) {
    SCOPED_TRACE(absl::StrCat(left, " bytes left"));
    ASSERT_OK_AND_ASSIGN(Connection conn, OpenWithoutLookaside());
    absl::Status status = conn.Transaction(
        [&]() -> absl::Status {
          sqlite3_hard_heap_limit64(sqlite3_memory_used() + left);
          RETURN_IF_ERROR(conn.Exec("INSERT INTO t (id) VALUES (1)"));
          return conn.Exec("INSERT INTO t (id) VALUES (2)");
        },
        Durability::kSync);
    sqlite3_hard_heap_limit64(0);
    done = status.ok();
    EXPECT_THAT(Synchronous(conn), IsOkAndHolds(1)) << status;
  }
  EXPECT_TRUE(done);
}

}  // namespace
}  // namespace dcfs::sqlite3
