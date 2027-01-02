// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/hidden_name_notes.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/cache.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_names.h"
#include "dcfs/sql_statements.h"

namespace dcfs {

namespace {

// What `read` makes of the one row that `sql` has at most.
template <typename T>
absl::StatusOr<std::optional<T>> OneRow(
    sqlite3::Connection &db, std::string_view sql,
    absl::FunctionRef<absl::StatusOr<T>(sqlite3::Statement &)> read) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(sql));
  std::optional<T> value;
  absl::StatusOr<bool> has_row = stmt->Step();
  absl::Status status = has_row.status();
  if (has_row.ok() && *has_row) {
    absl::StatusOr<T> got = read(*stmt);
    status = got.status();
    if (got.ok()) value = *std::move(got);
  }
  status.Update(stmt->Reset());
  RETURN_IF_ERROR(status);
  return value;
}

// None if there is none yet. The error does not quote what was read, which may
// be a key.
absl::StatusOr<std::optional<HiddenNameKey>> ReadKey(sqlite3::Connection &db) {
  return OneRow<HiddenNameKey>(
      db, kSqlGetHiddenNameKey,
      [](sqlite3::Statement &row) -> absl::StatusOr<HiddenNameKey> {
        auto bytes = row.Column<std::vector<uint8_t>>(0);
        HiddenNameKey key;
        if (bytes.size() != key.bytes.size()) {
          return InvalidArgumentErrorBuilder()
                 << "the key of the hidden names has " << bytes.size()
                 << " bytes, not " << key.bytes.size();
        }
        std::ranges::copy(bytes, key.bytes.begin());
        return key;
      });
}

absl::Status WriteKey(sqlite3::Connection &db, const HiddenNameKey &key) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   db.Prepared(kSqlSetHiddenNameKey));
  RETURN_IF_ERROR(stmt->BindSecret(1, key.bytes));
  return stmt->ExecuteOnce();
}

absl::Status BindHandle(sqlite3::Statement &stmt, int first,
                        const FileHandle &handle) {
  RETURN_IF_ERROR(stmt.Bind(first, handle.handle_type));
  return stmt.Bind(first + 1, std::span<const uint8_t>(handle.bytes));
}

absl::StatusOr<FileHandle> HandleAt(sqlite3::Statement &row, int first) {
  FileHandle handle;
  ASSIGN_OR_RETURN(handle.handle_type, row.ColumnInRange<int>(first));
  handle.bytes = row.Column<std::vector<uint8_t>>(first + 1);
  return handle;
}

absl::StatusOr<std::optional<TakenName>> ReadTaken(sqlite3::Connection &db) {
  return OneRow<TakenName>(
      db, kSqlGetTakenName,
      [](sqlite3::Statement &row) -> absl::StatusOr<TakenName> {
        ASSIGN_OR_RETURN(FileHandle directory, HandleAt(row, 2));
        return TakenName{.directory = std::move(directory),
                         .name = row.Column<std::string>(0),
                         .hidden_name = row.Column<std::string>(1)};
      });
}

}  // namespace

absl::Status ForgetSettledObjects(sqlite3::Connection &db,
                                  std::string_view boot_id) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   db.Prepared(kSqlForgetLateObjects));
  RETURN_IF_ERROR(stmt->Bind(1, boot_id));
  return stmt->ExecuteOnce();
}

absl::StatusOr<HiddenNameNotes> HiddenNameNotes::Open(
    Cache &cache, absl::FunctionRef<absl::StatusOr<HiddenNameKey>()> new_key) {
  WriteLock lock(cache);
  sqlite3::Connection &db = lock.db();
  ASSIGN_OR_RETURN(std::optional<HiddenNameKey> key, ReadKey(db));
  if (!key.has_value()) {
    ASSIGN_OR_RETURN(key, new_key());
    RETURN_IF_ERROR(db.Transaction([&] { return WriteKey(db, *key); },
                                   sqlite3::Durability::kSync));
  }
  return HiddenNameNotes(cache, *key);
}

absl::StatusOr<HiddenNameNotes::Before> HiddenNameNotes::BeginRun(
    std::string_view boot_id) {
  WriteLock lock(*cache_);
  sqlite3::Connection &db = lock.db();
  ASSIGN_OR_RETURN(
      std::optional<Before> before,
      OneRow<Before>(db, kSqlGetBootsOfRuns, [&](sqlite3::Statement &row) {
        auto last = row.Column<std::optional<std::string>>(0);
        auto missed = row.Column<std::optional<std::string>>(1);
        return Before{
            .on_this_boot = !last.has_value() || last == boot_id,
            .cache_missed_removals = !last.has_value() || missed == boot_id};
      }));
  if (!before.has_value()) {
    return FailedPreconditionErrorBuilder()
           << "Corrupt cache: the cache_state row is missing";
  }
  std::optional<std::string_view> missed;
  if (before->cache_missed_removals) missed = boot_id;
  RETURN_IF_ERROR(db.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(sqlite3::Statement * write,
                     db.Prepared(kSqlSetMissedBootId));
    RETURN_IF_ERROR(write->Bind(1, missed));
    RETURN_IF_ERROR(write->ExecuteOnce());
    return ForgetSettledObjects(db, boot_id);
  }));
  // Not a kSync transaction, which syncs nothing if the boot is the same: the
  // run before may have been killed between a commit and its sync, and this one
  // goes by what it read.
  RETURN_IF_ERROR(db.MakeDurable());
  return *before;
}

absl::Status HiddenNameNotes::Note(const NotedDirectory &noted,
                                   sqlite3::Durability durability) {
  WriteLock lock(*cache_);
  sqlite3::Connection &db = lock.db();
  RETURN_IF_ERROR(db.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlNoteDirectory));
    RETURN_IF_ERROR(BindHandle(*stmt, 1, noted.directory));
    RETURN_IF_ERROR(stmt->Bind(3, noted.boot_id));
    RETURN_IF_ERROR(stmt->Bind(4, int64_t{noted.connection}));
    return stmt->ExecuteOnce();
  }));
  // Not a kSync transaction: if the note is there it writes nothing, and then
  // syncs nothing either.
  return durability == sqlite3::Durability::kSync ? db.MakeDurable()
                                                  : absl::OkStatus();
}

absl::Status HiddenNameNotes::Forget(const FileHandle &directory) {
  WriteLock lock(*cache_);
  sqlite3::Connection &db = lock.db();
  return db.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                     db.Prepared(kSqlForgetNotedDirectory));
    RETURN_IF_ERROR(BindHandle(*stmt, 1, directory));
    return stmt->ExecuteOnce();
  });
}

absl::StatusOr<std::vector<NotedDirectory>> HiddenNameNotes::Directories() {
  WriteLock lock(*cache_);
  sqlite3::Connection &db = lock.db();
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   db.Prepared(kSqlListNotedDirectories));
  std::vector<NotedDirectory> all;
  RETURN_IF_ERROR(
      stmt->ForEachRow([&](sqlite3::Statement &row) -> absl::Status {
        NotedDirectory noted;
        ASSIGN_OR_RETURN(noted.directory, HandleAt(row, 0));
        noted.boot_id = row.Column<std::string>(2);
        ASSIGN_OR_RETURN(noted.connection, row.ColumnInRange<uint32_t>(3));
        all.push_back(std::move(noted));
        return absl::OkStatus();
      }));
  return all;
}

absl::Status HiddenNameNotes::Take(const TakenName &taken) {
  WriteLock lock(*cache_);
  sqlite3::Connection &db = lock.db();
  return db.Transaction(
      [&]() -> absl::Status {
        ASSIGN_OR_RETURN(std::optional<TakenName> before, ReadTaken(db));
        if (before.has_value()) {
          return FailedPreconditionErrorBuilder()
                 << "another name has not come back yet";
        }
        ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlTakeName));
        RETURN_IF_ERROR(BindHandle(*stmt, 1, taken.directory));
        RETURN_IF_ERROR(stmt->Bind(3, BlobOf(taken.name)));
        RETURN_IF_ERROR(stmt->Bind(4, BlobOf(taken.hidden_name)));
        return stmt->ExecuteOnce();
      },
      sqlite3::Durability::kSync);
}

absl::Status HiddenNameNotes::GiveBack() {
  WriteLock lock(*cache_);
  sqlite3::Connection &db = lock.db();
  return db.Transaction(
      [&]() -> absl::Status {
        ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                         db.Prepared(kSqlGiveNameBack));
        return stmt->ExecuteOnce();
      },
      sqlite3::Durability::kSync);
}

absl::Status HiddenNameNotes::NoteLate(sqlite3::Connection &db,
                                       std::span<const LateObject> objects,
                                       std::string_view boot_id) {
  return db.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                     db.Prepared(kSqlNoteLateObject));
    for (const LateObject &late : objects) {
      RETURN_IF_ERROR(BindHandle(*stmt, 1, late.object));
      RETURN_IF_ERROR(stmt->Bind(3, late.ino));
      RETURN_IF_ERROR(stmt->Bind(4, late.changed));
      RETURN_IF_ERROR(stmt->Bind(5, boot_id));
      RETURN_IF_ERROR(stmt->ExecuteOnce());
    }
    return absl::OkStatus();
  });
}

absl::StatusOr<std::vector<LateObject>> HiddenNameNotes::Late() {
  WriteLock lock(*cache_);
  sqlite3::Connection &db = lock.db();
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlListLateObjects));
  std::vector<LateObject> all;
  RETURN_IF_ERROR(
      stmt->ForEachRow([&](sqlite3::Statement &row) -> absl::Status {
        LateObject late;
        ASSIGN_OR_RETURN(late.object, HandleAt(row, 0));
        late.ino = row.Column<uint64_t>(2);
        ASSIGN_OR_RETURN(late.changed, row.ColumnInRange<bool>(3));
        all.push_back(std::move(late));
        return absl::OkStatus();
      }));
  return all;
}

absl::StatusOr<std::optional<TakenName>> HiddenNameNotes::Taken() {
  WriteLock lock(*cache_);
  return ReadTaken(lock.db());
}

}  // namespace dcfs
