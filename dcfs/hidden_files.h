// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_HIDDEN_FILES_H_
#define DCFS_HIDDEN_FILES_H_
// The removed files that dcfs keeps by hidden names (dcfs/hidden_names.h), as
// far as this run knows them: in memory alone, since a later run finds the
// names by listing (formal/nfs_removal.tla, rule 8: `mine`).

#include <cstdint>
#include <string>
#include <utility>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_names.h"

namespace dcfs {

// One hidden name.
struct HiddenFile {
  FileHandle directory;
  std::string name;
  uint64_t ino = 0;  // the file's

  friend bool operator==(const HiddenFile &, const HiddenFile &) = default;
  template <typename H>
  friend H AbslHashValue(H h, const HiddenFile &file) {
    return H::combine(std::move(h), file.directory, file.name, file.ino);
  }
};

class HiddenFiles {
 public:
  explicit HiddenFiles(const HiddenNameKey &key) : key_(key) {}

  // Never logged.
  const HiddenNameKey &key() const { return key_; }

  // Neither does anything if it is so already.
  void Add(HiddenFile file);
  void Remove(const HiddenFile &file);

  // How many hidden names the file `ino` has: links that the server counts, and
  // that no program is told of.
  uint64_t LinksOf(uint64_t ino) const;

 private:
  HiddenNameKey key_;
  absl::flat_hash_set<HiddenFile> files_;
  // Of `files_`, by inode number: none is 0.
  absl::flat_hash_map<uint64_t, uint64_t> links_;
};

}  // namespace dcfs

#endif  // DCFS_HIDDEN_FILES_H_
