// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/connection_watch.h"

#include <array>
#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "sqlite3.h"

namespace dcfs {

namespace {

// Under this name a connection has its Watched.
constexpr char kClientData[] = "dcfs::ConnectionWatch";

}  // namespace

// One connection, which owns it (sqlite3_set_clientdata). Used by the thread
// that uses the connection, and by no other at the same time.
class ConnectionWatch::Watched final : public sqlite3::ConnectionObserver {
 public:
  Watched(const ConnectionWatch &watch, ::sqlite3 *absl_nonnull db,
          sqlite3::ConnectionObserver &events)
      : watch_(watch), db_(db), events_(events) {}

  void SqliteStep(std::string_view sql) override {
    events_.SqliteStep(sql);
    // SQLite calls for each instruction only while there is a hook.
    bool wanted = watch_.hook_.load() != nullptr;
    if (wanted) stepped_ = sql;
    if (wanted == is_set_) return;
    is_set_ = wanted;
    CHECK_EQ(sqlite3_trace_v2(db_, wanted ? SQLITE_TRACE_STMT : 0,
                              wanted ? Begins : nullptr, this),
             SQLITE_OK);
    sqlite3_progress_handler(db_, wanted ? 1 : 0, wanted ? Ran : nullptr, this);
  }
  void SqliteTransaction(bool durable) override;

 private:
  static int Begins(unsigned /*event*/, void *absl_nonnull self,
                    void *absl_nullable /*statement*/, void *absl_nonnull sql) {
    auto &watched = *static_cast<Watched *>(self);
    if (StatementHook *hook = watched.watch_.hook_.load()) {
      watched.fails_ = hook->Fails(static_cast<const char *>(sql));
    }
    return 0;
  }
  // SQLite asks after the first instruction of a statement, which is the one
  // that traces it, and before it reads a row.
  static int Ran(void *absl_nonnull self) {
    auto &watched = *static_cast<Watched *>(self);
    if (StatementHook *hook = watched.watch_.hook_.load()) {
      hook->RanInstruction(watched.stepped_);
    }
    return std::exchange(watched.fails_, false) ? 1 : 0;
  }

  const ConnectionWatch &watch_;
  ::sqlite3 *absl_nonnull const db_;
  sqlite3::ConnectionObserver &events_;
  // The text of the last step's statement, which may be gone when SQLite asks
  // as it prepares another one.
  std::string stepped_;
  bool is_set_ = false;
  bool fails_ = false;
};

void ConnectionWatch::Watched::SqliteTransaction(bool durable) {
  events_.SqliteTransaction(durable);
}

StatementHook::~StatementHook() = default;

AtEachStatement::~AtEachStatement() { watch_.SetHook(nullptr); }

CountsInstructions::~CountsInstructions() { watch_.SetHook(nullptr); }

absl::Status ConnectionWatch::Watch(sqlite3::Connection &db,
                                    sqlite3::ConnectionObserver &events) {
  if (sqlite3_get_clientdata(db.Get(), kClientData) != nullptr) {
    return AlreadyExistsErrorBuilder() << "the connection is watched";
  }
  auto watched = std::make_unique<Watched>(*this, db.Get(), events);
  Watched *observer = watched.get();
  // SQLite destroys it as it closes the connection, or now if this fails.
  if (sqlite3_set_clientdata(
          db.Get(), kClientData, watched.release(), [](void *absl_nonnull own) {
            std::unique_ptr<Watched> ends(static_cast<Watched *>(own));
          }) != SQLITE_OK) {
    return ResourceExhaustedErrorBuilder()
           << "no memory to watch the connection";
  }
  db.set_observer(observer);
  return absl::OkStatus();
}

void ConnectionWatch::SetHook(StatementHook *absl_nullable hook) {
  StatementHook *before = hook_.exchange(hook);
  CHECK(hook == nullptr || before == nullptr) << "a hook is set";
}

bool FailsAStatement::FailsNow(std::string_view sql) {
  if (absl::c_any_of(
          std::to_array<std::string_view>(
              {"--", "BEGIN", "COMMIT", "ROLLBACK", "SAVEPOINT", "RELEASE"}),
          [&](std::string_view word) { return sql.starts_with(word); })) {
    return false;
  }
  if (!only_.empty() && !absl::c_linear_search(only_, sql)) return false;
  return left_.fetch_sub(1) == 1;
}

}  // namespace dcfs
