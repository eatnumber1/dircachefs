// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_WRITTEN_FILES_H_
#define DCFS_WRITTEN_FILES_H_

#include <cstddef>
#include <cstdint>
#include <optional>

#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "dcfs/fd.h"

namespace dcfs {

// DirCacheFS::written_: the inodes that had a writable open during a run and
// whose last FORGET has not come, each with the O_PATH descriptor held from
// its last close, if any (design.md, "mmap after close"; at most `max_held`
// hold one: review M-1). The entries and the count of those holding a
// descriptor are one thing: only Add, Hold, Take and Clear change either,
// each leaving the count equal to the number holding, so that no caller can
// break it and no check needs to count them again. Not thread-safe.
class WrittenFiles {
 public:
  // `max_held`: the most entries that may hold a descriptor.
  explicit WrittenFiles(size_t max_held = 0) : max_held_(max_held) {}

  ~WrittenFiles() = default;
  // Neither copied nor moved: a moved-from object would hold a count and no
  // entries, and the cap is set once.
  WrittenFiles(WrittenFiles &&) = delete;
  WrittenFiles &operator=(WrittenFiles &&) = delete;
  WrittenFiles(const WrittenFiles &) = delete;
  WrittenFiles &operator=(const WrittenFiles &) = delete;

  size_t entries() const { return entries_.size(); }
  // How many entries hold a descriptor, and the most that may.
  size_t held() const { return held_; }
  size_t max_held() const { return max_held_; }
  // Whether one more entry may hold a descriptor.
  bool HasRoom() const { return held_ < max_held_; }
  bool Contains(int64_t id) const { return entries_.contains(id); }
  // Whether `id` has an entry and it holds a descriptor.
  bool Holds(int64_t id) const;
  // Calls `each` with every entry and whether it holds a descriptor.
  void ForEach(absl::FunctionRef<void(int64_t, bool)> each) const;

  // Gives `id` an entry that holds no descriptor, if it has none.
  void Add(int64_t id) { entries_.try_emplace(id); }
  // Gives `id`'s entry `fd`. A caller that has not checked what it needs
  // (an entry that holds none, room under the cap: Contains, Holds,
  // HasRoom) gets a FailedPrecondition naming what is missing; nothing
  // changes and `fd` is closed.
  absl::Status Hold(int64_t id, FileDescriptor fd);
  // Removes `id`'s entry and returns its descriptor, if it held one.
  std::optional<FileDescriptor> Take(int64_t id);
  // Removes every entry, closing the descriptors.
  void Clear();

 private:
  absl::flat_hash_map<int64_t, std::optional<FileDescriptor>> entries_;
  size_t held_ = 0;
  const size_t max_held_;
};

}  // namespace dcfs

#endif  // DCFS_WRITTEN_FILES_H_
