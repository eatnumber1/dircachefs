// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_HIDDEN_NAME_NOTES_H_
#define DCFS_HIDDEN_NAME_NOTES_H_
// The database beside the cache's that has what must outlive a deleted cache:
// the key of the names that dcfs gives removed files (dcfs/hidden_names.h), the
// directories that may have such names, and a name that a replacement took away
// and has not given back. NFS sources only. (formal/nfs_removal.tla, rules 4, 5
// and 13: `noted`, `synced`, `before`, `intent` and `ran`.)

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_names.h"
#include "dcfs/sqlite.h"

namespace dcfs {

// The database's name for the cache database `cache_db`, a file name in the
// same directory: one for each cache, as several may share a directory.
std::string HiddenNameNotesFor(std::string_view cache_db);

// A directory in which a run made a hidden name, or was about to.
struct NotedDirectory {
  FileHandle directory;
  // Of the run's boot, by /proc/sys/kernel/random/boot_id.
  std::string boot_id;
  // The number of the run's FUSE connection, which may outlive the run.
  uint32_t connection = 0;

  friend bool operator==(const NotedDirectory &,
                         const NotedDirectory &) = default;
};

// A name that dcfs renamed to a hidden one so that another file can have it: if
// neither has it, the file gets it back.
struct TakenName {
  FileHandle directory;
  std::string name;
  std::string hidden_name;

  friend bool operator==(const TakenName &, const TakenName &) = default;
};

class HiddenNameNotes {
 public:
  // Opens the database that `db` is of, or makes one in an empty `db` with the
  // key that `new_key` gives, durably: nothing is made with a key that a power
  // loss could take. FailedPrecondition if `db` is another program's or of a
  // version that this dcfs does not know.
  static absl::StatusOr<HiddenNameNotes> Open(
      sqlite3::Connection db,
      absl::FunctionRef<absl::StatusOr<HiddenNameKey>()> new_key);

  // Never logged.
  const HiddenNameKey &key() const { return key_; }

  // A run begins on `boot_id`, durably, as is then all that an earlier run
  // left here. Whether an earlier one did on the same
  // boot: the client may then still remove names of its own, for that one.
  absl::StatusOr<bool> BeginRun(std::string_view boot_id);

  // Notes `noted`, before a hidden name is made there. A kill takes nothing of
  // it; `durability` says whether a power loss may. If this fails, a later run
  // may not find the names of that directory.
  absl::Status Note(const NotedDirectory &noted,
                    sqlite3::Durability durability);

  // `directory` has no hidden name any more, or is gone: its notes of every run
  // go. A power loss may bring them back, which costs a listing.
  absl::Status Forget(const FileHandle &directory);

  // The directories noted, by every run, in the order of their notes.
  absl::StatusOr<std::vector<NotedDirectory>> Directories();

  // Before `taken` is taken from its file, and once it need not come back, each
  // durably. A run has one at a time: FailedPrecondition for a second.
  absl::Status Take(const TakenName &taken);
  absl::Status GiveBack();
  absl::StatusOr<std::optional<TakenName>> Taken();

  // Closes the database.
  absl::Status Close() { return db_.Close(); }

 private:
  HiddenNameNotes(sqlite3::Connection db, HiddenNameKey key)
      : db_(std::move(db)), key_(key) {}

  sqlite3::Connection db_;
  HiddenNameKey key_;
};

}  // namespace dcfs

#endif  // DCFS_HIDDEN_NAME_NOTES_H_
