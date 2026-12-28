// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_HIDDEN_NAME_NOTES_H_
#define DCFS_HIDDEN_NAME_NOTES_H_
// The database beside the cache's that has what must outlive a deleted cache:
// the key of the names that dcfs gives removed files (dcfs/hidden_names.h), the
// directories that may have such names, a name that a replacement took away and
// has not given back, and what a killed run's last request may still change.
// NFS sources only. (formal/nfs_removal.tla, rules 4, 5 and 13: `noted`,
// `synced`, `before`, `intent` and `ran`.)

#include <cstdint>
#include <optional>
#include <span>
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

// An object that a run was changing when it was killed: the server may do the
// change at any time until the client machine has booted (row F3155).
struct LateObject {
  FileHandle object;
  uint64_t ino = 0;
  // Whether it is one of those of the change itself. (Else a run after that one
  // found it in a directory which is, and it may be what the change makes.)
  bool changed = false;

  friend bool operator==(const LateObject &, const LateObject &) = default;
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

  // What the NFS client may still do for runs before this one.
  struct Before {
    // One ran on this boot, or that is not known: the client may still remove
    // names of its own, for that one.
    bool on_this_boot = false;
    // Such a one, whose removals the cache was not told of: it was made anew
    // since, or is an older one that was put back. Until the next boot nothing
    // in the cache says which directories may have such a name (rule 13:
    // `doubts`).
    bool cache_missed_removals = false;

    friend bool operator==(const Before &, const Before &) = default;
  };
  // A run begins on `boot_id`, durably, as is then all that an earlier run
  // left here. `cache_boot_id` is the boot of the last run that the cache knows
  // of.
  absl::StatusOr<Before> BeginRun(std::string_view boot_id,
                                  std::optional<std::string> cache_boot_id);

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

  // Notes `objects` for every later run on `boot_id`. A kill takes nothing of
  // it; a power loss may, and ends the boot.
  absl::Status NoteLate(std::span<const LateObject> objects,
                        std::string_view boot_id);
  // Those noted on the boot of the run that began last (BeginRun).
  absl::StatusOr<std::vector<LateObject>> Late();

  // The failure of its disk that the connection holds
  // (sqlite3::Connection::StorageFailure): nothing is noted from then on. What
  // was noted before stands, so the next start reads the same file again.
  absl::Status StorageFailure() const { return db_.StorageFailure(); }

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
