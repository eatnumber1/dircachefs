// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_HIDDEN_NAME_NOTES_H_
#define DCFS_HIDDEN_NAME_NOTES_H_
// What the cache database has of the removed files that dcfs keeps by hidden
// names (dcfs/hidden_names.h): the key of those names, the directories that may
// have one, a name that a replacement took away and has not given back, and
// what a killed run's last request may still change. NFS sources only. It is
// nowhere else, so it goes if the cache is deleted (docs/nfs-source.md), and
// stays if a start makes a cold one (kTablesOfNotes in dcfs/migrate.h).
// (formal/nfs_removal.tla, rules 4, 5 and 13: `noted`, `synced`, `before` and
// `intent`.)

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/sqlite.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_names.h"

namespace dcfs {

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

// Forgets what a run noted on another boot than `boot_id`: the server did it
// or never will.
absl::Status ForgetSettledObjects(sqlite3::Connection &db,
                                  std::string_view boot_id);

class HiddenNameNotes {
 public:
  // Those of the cache in `db`, whose schema is there (Migrate). If it has no
  // key yet it gets the one that `new_key` gives, durably: nothing is made with
  // a key that a power loss could take. `db` outlives them.
  static absl::StatusOr<HiddenNameNotes> Open(
      sqlite3::Connection &db,
      absl::FunctionRef<absl::StatusOr<HiddenNameKey>()> new_key);

  // Never logged.
  const HiddenNameKey &key() const { return key_; }

  // What the NFS client may still do for runs before this one.
  struct Before {
    // One ran on this boot, or that is not known: the client may still remove
    // names of its own, for that one.
    bool on_this_boot = false;
    // Such a one, whose removals this cache was not told of: it was made since.
    // Until the next boot nothing in the cache says which directories may have
    // such a name (rule 13: `doubts`).
    bool cache_missed_removals = false;

    friend bool operator==(const Before &, const Before &) = default;
  };
  // A run begins on `boot_id`, before the cache takes it for its last
  // (cache_state.boot_id). It is durable then, as is all that an earlier run
  // left here.
  absl::StatusOr<Before> BeginRun(std::string_view boot_id);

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

 private:
  HiddenNameNotes(sqlite3::Connection &db, HiddenNameKey key)
      : db_(&db), key_(key) {}

  sqlite3::Connection *absl_nonnull const db_;
  HiddenNameKey key_;
};

}  // namespace dcfs

#endif  // DCFS_HIDDEN_NAME_NOTES_H_
