// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_HIDDEN_FILES_H_
#define DCFS_HIDDEN_FILES_H_
// The removed files that dcfs keeps by hidden names (dcfs/hidden_names.h), as
// far as this run knows them: in memory alone, since a later run finds the
// names by listing (formal/nfs_removal.tla, rule 8: `mine`).

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/sqlite.h"

namespace dcfs {

// A name in a directory, by the directory's nodeid (metadata_cache.h).
struct NameInDirectory {
  int64_t directory = 0;
  std::string name;

  friend auto operator<=>(const NameInDirectory &,
                          const NameInDirectory &) = default;
};

class HiddenFiles {
 public:
  // Of a run on `boot_id` whose FUSE connection is `connection`.
  HiddenFiles(HiddenNameNotes notes, std::string_view boot_id,
              uint32_t connection)
      : notes_(std::move(notes)), boot_id_(boot_id), connection_(connection) {}

  // Never logged.
  const HiddenNameKey &key() const { return notes_.key(); }

  // Notes `directory` for a later run (HiddenNameNotes::Note), before a hidden
  // name is made in it.
  absl::Status Note(const FileHandle &directory,
                    sqlite3::Durability durability);

  // Those noted, by every run.
  absl::StatusOr<std::vector<NotedDirectory>> Directories() {
    return notes_.Directories();
  }

  // A hidden name for `file` in the directory whose nodeid is `directory`,
  // known from here on: before the server is asked for it.
  std::string Make(const HiddenNameFile &file, int64_t directory,
                   uint64_t random);

  // Neither does anything if it is so already.
  void Add(uint64_t ino, NameInDirectory name);
  void Remove(uint64_t ino, const NameInDirectory &name);

  // The hidden names of the file `ino`: links that the server counts, and that
  // no program is told of.
  std::vector<NameInDirectory> NamesOf(uint64_t ino) const;
  uint64_t LinksOf(uint64_t ino) const;

  // The names by which dcfs has opened a file since the kernel last forgot it:
  // a program may have it open or mapped on what the client knows by that name
  // (rule 3, `used`). Files are given by nodeid.
  void Opened(int64_t id, NameInDirectory name);
  // It was opened, but by which name is not known: as if by each.
  void OpenedByAny(int64_t id);
  bool MayBeOpenBy(int64_t id, const NameInDirectory &name) const;
  void Renamed(int64_t id, const NameInDirectory &from, NameInDirectory to);
  void Forgotten(int64_t id);

 private:
  struct Opens {
    absl::btree_set<NameInDirectory> names;
    bool any = false;
  };

  HiddenNameNotes notes_;
  std::string boot_id_;
  uint32_t connection_ = 0;
  // By inode number: no set is empty.
  absl::flat_hash_map<uint64_t, absl::btree_set<NameInDirectory>> files_;
  absl::flat_hash_map<int64_t, Opens> opens_;
};

}  // namespace dcfs

#endif  // DCFS_HIDDEN_FILES_H_
