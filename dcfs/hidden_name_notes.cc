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
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_names.h"
#include "dcfs/sqlite.h"

namespace dcfs {

namespace {

// "dcfn" in ASCII: SQLite's application_id, by which this file is dcfs's.
constexpr int64_t kApplicationId = 0x6463'666e;
// One up at each change of kSchema.
constexpr int64_t kVersion = 2;

// `one` keeps a table at one row.
// `missed_boot_id` is the boot on which a run began with a cache that had
// missed the removals of an earlier one (HiddenNameNotes::Before).
constexpr std::string_view kSchema = R"sql(
CREATE TABLE run (
  one INTEGER PRIMARY KEY CHECK (one = 1),
  key BLOB NOT NULL,
  boot_id TEXT NULL,
  missed_boot_id TEXT NULL
) STRICT;
CREATE TABLE noted (
  seq INTEGER PRIMARY KEY,
  handle_type INTEGER NOT NULL,
  handle BLOB NOT NULL,
  boot_id TEXT NOT NULL,
  connection INTEGER NOT NULL,
  UNIQUE (handle_type, handle, boot_id, connection)
) STRICT;
CREATE TABLE taken (
  one INTEGER PRIMARY KEY CHECK (one = 1),
  handle_type INTEGER NOT NULL,
  handle BLOB NOT NULL,
  name BLOB NOT NULL,
  hidden_name BLOB NOT NULL
) STRICT;
CREATE TABLE late (
  handle_type INTEGER NOT NULL,
  handle BLOB NOT NULL,
  ino INTEGER NOT NULL,
  changed INTEGER NOT NULL CHECK (changed IN (0, 1)),
  boot_id TEXT NOT NULL,
  PRIMARY KEY (handle_type, handle)
) STRICT;
)sql";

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

absl::StatusOr<int64_t> Number(sqlite3::Connection &db, std::string_view sql) {
  ASSIGN_OR_RETURN(std::optional<int64_t> number,
                   OneRow<int64_t>(db, sql, [](sqlite3::Statement &row) {
                     return row.Column<int64_t>(0);
                   }));
  return number.value_or(0);
}

absl::Status Make(sqlite3::Connection &db, const HiddenNameKey &key) {
  return db.Transaction(
      [&]() -> absl::Status {
        RETURN_IF_ERROR(db.ExecScript(kSchema));
        RETURN_IF_ERROR(
            db.Exec(absl::StrCat("PRAGMA application_id = ", kApplicationId)));
        RETURN_IF_ERROR(
            db.Exec(absl::StrCat("PRAGMA user_version = ", kVersion)));
        ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                         db.Prepared("INSERT INTO run (one, key) VALUES (1, "
                                     "?)"));
        RETURN_IF_ERROR(stmt->BindSecret(1, key.bytes));
        return stmt->ExecuteOnce();
      },
      sqlite3::Durability::kSync);
}

// The error does not quote what was read, which may be a key.
absl::StatusOr<HiddenNameKey> ReadKey(sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(std::optional<std::vector<uint8_t>> bytes,
                   OneRow<std::vector<uint8_t>>(
                       db, "SELECT key FROM run", [](sqlite3::Statement &row) {
                         return row.Column<std::vector<uint8_t>>(0);
                       }));
  HiddenNameKey key;
  if (!bytes.has_value() || bytes->size() != key.bytes.size()) {
    return FailedPreconditionErrorBuilder()
           << "the key of the hidden names has "
           << (bytes.has_value() ? bytes->size() : 0) << " bytes, not "
           << key.bytes.size();
  }
  std::ranges::copy(*bytes, key.bytes.begin());
  return key;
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

}  // namespace

std::string HiddenNameNotesFor(std::string_view cache_db) {
  return absl::StrCat("hidden-name-key.", cache_db);
}

absl::StatusOr<HiddenNameNotes> HiddenNameNotes::Open(
    sqlite3::Connection db,
    absl::FunctionRef<absl::StatusOr<HiddenNameKey>()> new_key) {
  ASSIGN_OR_RETURN(int64_t tables,
                   Number(db, "SELECT count(*) FROM sqlite_schema"));
  ASSIGN_OR_RETURN(int64_t application, Number(db, "PRAGMA application_id"));
  ASSIGN_OR_RETURN(int64_t version, Number(db, "PRAGMA user_version"));
  if (tables == 0 && application == 0 && version == 0) {
    ASSIGN_OR_RETURN(HiddenNameKey key, new_key());
    RETURN_IF_ERROR(Make(db, key));
    return HiddenNameNotes(std::move(db), key);
  }
  if (application != kApplicationId) {
    return FailedPreconditionErrorBuilder()
           << "the database for the key of the hidden names is not dcfs's";
  }
  if (version != kVersion) {
    return FailedPreconditionErrorBuilder()
           << "the database for the key of the hidden names is of version "
           << version << ", and this dcfs knows version " << kVersion;
  }
  ASSIGN_OR_RETURN(HiddenNameKey key, ReadKey(db));
  return HiddenNameNotes(std::move(db), key);
}

absl::StatusOr<HiddenNameNotes::Before> HiddenNameNotes::BeginRun(
    std::string_view boot_id, std::optional<std::string> cache_boot_id) {
  ASSIGN_OR_RETURN(
      std::optional<Before> before,
      OneRow<Before>(db_, "SELECT boot_id, missed_boot_id FROM run",
                     [&](sqlite3::Statement &row) {
                       std::optional<std::string> last =
                           row.Column<std::optional<std::string>>(0);
                       bool on_this_boot = !last.has_value() || last == boot_id;
                       return Before{
                           .on_this_boot = on_this_boot,
                           .cache_missed_removals =
                               row.Column<std::optional<std::string>>(1) ==
                                   boot_id ||
                               (on_this_boot && cache_boot_id != boot_id)};
                     }));
  if (!before.has_value()) {
    return FailedPreconditionErrorBuilder()
           << "the database for the key of the hidden names has lost its row";
  }
  RETURN_IF_ERROR(db_.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(
        sqlite3::Statement * write,
        db_.Prepared("UPDATE run SET boot_id = ?1, missed_boot_id = "
                     "CASE WHEN ?2 THEN ?1 END"));
    RETURN_IF_ERROR(write->Bind(1, boot_id));
    RETURN_IF_ERROR(write->Bind(2, before->cache_missed_removals));
    RETURN_IF_ERROR(write->ExecuteOnce());
    ASSIGN_OR_RETURN(sqlite3::Statement * settled,
                     db_.Prepared("DELETE FROM late WHERE boot_id <> ?"));
    RETURN_IF_ERROR(settled->Bind(1, boot_id));
    return settled->ExecuteOnce();
  }));
  // Not a kSync transaction, which syncs nothing if the boot is the same: the
  // run before may have been killed between a commit and its sync, and this one
  // goes by what it read.
  RETURN_IF_ERROR(db_.MakeDurable());
  return *before;
}

absl::Status HiddenNameNotes::Note(const NotedDirectory &noted,
                                   sqlite3::Durability durability) {
  RETURN_IF_ERROR(db_.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(
        sqlite3::Statement * stmt,
        db_.Prepared("INSERT INTO noted (handle_type, handle, boot_id, "
                     "connection) VALUES (?, ?, ?, ?) "
                     "ON CONFLICT DO NOTHING"));
    RETURN_IF_ERROR(BindHandle(*stmt, 1, noted.directory));
    RETURN_IF_ERROR(stmt->Bind(3, noted.boot_id));
    RETURN_IF_ERROR(stmt->Bind(4, int64_t{noted.connection}));
    return stmt->ExecuteOnce();
  }));
  // Not a kSync transaction: if the note is there it writes nothing, and then
  // syncs nothing either.
  return durability == sqlite3::Durability::kSync ? db_.MakeDurable()
                                                  : absl::OkStatus();
}

absl::Status HiddenNameNotes::Forget(const FileHandle &directory) {
  return db_.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                     db_.Prepared("DELETE FROM noted WHERE handle_type = ? "
                                  "AND handle = ?"));
    RETURN_IF_ERROR(BindHandle(*stmt, 1, directory));
    return stmt->ExecuteOnce();
  });
}

absl::StatusOr<std::vector<NotedDirectory>> HiddenNameNotes::Directories() {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   db_.Prepared("SELECT handle_type, handle, boot_id, "
                                "connection FROM noted ORDER BY seq"));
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
  return db_.Transaction(
      [&]() -> absl::Status {
        ASSIGN_OR_RETURN(std::optional<TakenName> before, Taken());
        if (before.has_value()) {
          return FailedPreconditionErrorBuilder()
                 << "another name has not come back yet";
        }
        ASSIGN_OR_RETURN(
            sqlite3::Statement * stmt,
            db_.Prepared("INSERT INTO taken (one, handle_type, handle, name, "
                         "hidden_name) VALUES (1, ?, ?, ?, ?)"));
        RETURN_IF_ERROR(BindHandle(*stmt, 1, taken.directory));
        RETURN_IF_ERROR(stmt->Bind(3, BlobOf(taken.name)));
        RETURN_IF_ERROR(stmt->Bind(4, BlobOf(taken.hidden_name)));
        return stmt->ExecuteOnce();
      },
      sqlite3::Durability::kSync);
}

absl::Status HiddenNameNotes::GiveBack() {
  return db_.Transaction([&] { return db_.Exec("DELETE FROM taken"); },
                         sqlite3::Durability::kSync);
}

absl::Status HiddenNameNotes::NoteLate(std::span<const LateObject> objects,
                                       std::string_view boot_id) {
  return db_.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(
        sqlite3::Statement * stmt,
        db_.Prepared("INSERT INTO late (handle_type, handle, ino, changed, "
                     "boot_id) VALUES (?, ?, ?, ?, ?) ON CONFLICT DO UPDATE "
                     "SET changed = max(changed, excluded.changed)"));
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
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   db_.Prepared("SELECT handle_type, handle, ino, changed "
                                "FROM late ORDER BY ino"));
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
  return OneRow<TakenName>(
      db_, "SELECT name, hidden_name, handle_type, handle FROM taken",
      [](sqlite3::Statement &row) -> absl::StatusOr<TakenName> {
        ASSIGN_OR_RETURN(FileHandle directory, HandleAt(row, 2));
        return TakenName{.directory = std::move(directory),
                         .name = row.Column<std::string>(0),
                         .hidden_name = row.Column<std::string>(1)};
      });
}

}  // namespace dcfs
