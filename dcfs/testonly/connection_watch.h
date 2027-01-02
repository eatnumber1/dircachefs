// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_CONNECTION_WATCH_H_
#define DCFS_TESTONLY_CONNECTION_WATCH_H_

// What a test sees of the statements of a database, and makes of them, on every
// connection of it. SQLite has its observers, its trace and its progress
// handler for one connection alone: a test that sets them on the connection
// that writes sees none of what is read by another one, and stays green.

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/attributes.h"
#include "absl/base/nullability.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "bedrock/sqlite.h"

namespace dcfs {

// Is told of the statements of each connection that a ConnectionWatch has, by
// the thread that runs them.
class StatementHook {
 public:
  StatementHook() = default;
  StatementHook(const StatementHook &) = delete;
  StatementHook &operator=(const StatementHook &) = delete;
  StatementHook(StatementHook &&) = delete;
  StatementHook &operator=(StatementHook &&) = delete;
  virtual ~StatementHook();

  // A run of `sql` begins. Whether it is to fail at its first step, as one that
  // cannot read its file does. (A trigger begins as a comment, "-- ...".)
  virtual bool Fails(std::string_view sql) = 0;
  // `sql` ran an instruction of SQLite's virtual machine. (What SQLite does to
  // prepare the next statement is told as of the one before.)
  virtual void RanInstruction(std::string_view sql) = 0;
};

// Outlives the connections that it watches.
class ConnectionWatch {
 public:
  ConnectionWatch() = default;
  ConnectionWatch(const ConnectionWatch &) = delete;
  ConnectionWatch &operator=(const ConnectionWatch &) = delete;
  ConnectionWatch(ConnectionWatch &&) = delete;
  ConnectionWatch &operator=(ConnectionWatch &&) = delete;
  ~ConnectionWatch() = default;

  // Watches `db` until it is closed or has another observer: the `on_open` of
  // bedrock's Database::Open(). `events`, which outlives `db`, hears what an
  // observer of `db` does. AlreadyExists if `db` is watched.
  absl::Status Watch(sqlite3::Connection &db,
                     sqlite3::ConnectionObserver &events);

  // `hook` (null: none) is told of every statement that begins from now on, on
  // the connections there are and on those to come. There is one at a time. Not
  // while another thread runs a statement.
  void SetHook(StatementHook *absl_nullable hook);

 private:
  class Watched;

  std::atomic<StatementHook *absl_nullable> hook_ = nullptr;
};

// While alive, `fails` is called as each statement begins, and says whether it
// is to fail (StatementHook::Fails).
class AtEachStatement final : public StatementHook {
 public:
  AtEachStatement(ConnectionWatch &watch ABSL_ATTRIBUTE_LIFETIME_BOUND,
                  absl::AnyInvocable<bool(std::string_view sql)> fails)
      : watch_(watch), fails_(std::move(fails)) {
    watch_.SetHook(this);
  }
  AtEachStatement(const AtEachStatement &) = delete;
  AtEachStatement &operator=(const AtEachStatement &) = delete;
  AtEachStatement(AtEachStatement &&) = delete;
  AtEachStatement &operator=(AtEachStatement &&) = delete;
  ~AtEachStatement() override;

  bool Fails(std::string_view sql) override { return fails_(sql); }
  void RanInstruction(std::string_view /*sql*/) override {}

 private:
  ConnectionWatch &watch_;
  absl::AnyInvocable<bool(std::string_view sql)> fails_;
};

// While alive, the `at`-th run (from 1) of a statement that reads or changes
// rows fails at its first step. (One that ends a transaction fails by ending it
// otherwise: FailedRestoreTest.) If `only` is given, of those statements alone.
class FailsAStatement {
 public:
  FailsAStatement(ConnectionWatch &watch ABSL_ATTRIBUTE_LIFETIME_BOUND,
                  int64_t at, const std::vector<std::string_view> &only = {})
      : left_(at),
        only_(only.begin(), only.end()),
        each_(watch, [this](std::string_view sql) { return FailsNow(sql); }) {}
  FailsAStatement(const FailsAStatement &) = delete;
  FailsAStatement &operator=(const FailsAStatement &) = delete;
  FailsAStatement(FailsAStatement &&) = delete;
  FailsAStatement &operator=(FailsAStatement &&) = delete;
  ~FailsAStatement() = default;

  bool failed() const { return left_.load() <= 0; }

 private:
  bool FailsNow(std::string_view sql);

  std::atomic<int64_t> left_;
  const std::vector<std::string> only_;
  AtEachStatement each_;
};

// Counts the instructions of SQLite's virtual machine while alive: a scan of a
// table is one step of its statement, whatever it passes over. Without those of
// the statements that begin with `but`, if that is given.
class CountsInstructions final : public StatementHook {
 public:
  explicit CountsInstructions(ConnectionWatch &watch
                                  ABSL_ATTRIBUTE_LIFETIME_BOUND,
                              std::string_view but = "")
      : watch_(watch), but_(but) {
    watch_.SetHook(this);
  }
  CountsInstructions(const CountsInstructions &) = delete;
  CountsInstructions &operator=(const CountsInstructions &) = delete;
  CountsInstructions(CountsInstructions &&) = delete;
  CountsInstructions &operator=(CountsInstructions &&) = delete;
  ~CountsInstructions() override;

  bool Fails(std::string_view /*sql*/) override { return false; }
  void RanInstruction(std::string_view sql) override {
    if (but_.empty() || !sql.starts_with(but_)) count_.fetch_add(1);
  }

  // Those since the last call, or else since the beginning.
  int64_t Take() { return count_.exchange(0); }

 private:
  ConnectionWatch &watch_;
  const std::string but_;
  std::atomic<int64_t> count_ = 0;
};

}  // namespace dcfs

#endif  // DCFS_TESTONLY_CONNECTION_WATCH_H_
