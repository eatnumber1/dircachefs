// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The readings of directories' names that a request was interrupted amid, each
// at the place where the next request goes on with it (formal/listing.tla, rule
// 4). Without them a program whose timer is shorter than the reading of a large
// directory would never come to the end of its listing, which natively it does:
// an open directory keeps its place.
#ifndef DCFS_INTERRUPTED_READINGS_H_
#define DCFS_INTERRUPTED_READINGS_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "bedrock/fd.h"

namespace dcfs {

// The reading of one directory's names, in parts.
class DirectoryNames {
 public:
  // `fd` is open for this reading alone, so that nothing else moves its place.
  // `epoch` is the directory's (DirEpoch) as the reading begins: it moves when
  // the directory is found changed behind dcfs.
  DirectoryNames(FileDescriptor fd, int64_t epoch)
      : fd_(std::move(fd)), epoch_(epoch) {}

  const FileDescriptor &fd() const { return fd_; }
  int64_t epoch() const { return epoch_; }
  // What each getdents64 gave, as it gave it, in words: 40 bytes for a name of
  // 20 characters, where a string of its own takes 40 to 104.
  const std::vector<std::vector<uint64_t>> &parts() const { return parts_; }
  // The names that changed through dcfs since the reading began. It may have
  // met one or not, or twice.
  const absl::btree_set<std::string> &changed() const { return changed_; }

  // How many of parts(), from the first, have their names in the cache.
  size_t recorded() const { return recorded_; }

  void AddPart(std::vector<uint64_t> part);
  void MarkRecorded(size_t parts) { recorded_ = parts; }
  void AddChanged(std::string_view name);

  // The memory that the names take, about, and that of the changed ones.
  size_t bytes() const { return bytes_; }
  size_t changed_bytes() const { return changed_bytes_; }

 private:
  FileDescriptor fd_;
  int64_t epoch_;
  size_t recorded_ = 0;
  std::vector<std::vector<uint64_t>> parts_;
  absl::btree_set<std::string> changed_;
  size_t bytes_ = 0;
  size_t changed_bytes_ = 0;
};

// Those that wait for their next request, by the directory's inode id.
class InterruptedReadings {
 public:
  // The most memory that they take together. The names of a directory of three
  // million files are as much. Past it the one that was left the longest ago is
  // dropped, and its directory is read from the start again. The last one left
  // stays, however many names it read, or a program that lists a larger
  // directory would not come to its end.
  static constexpr size_t kMostBytes = size_t{128} << 20;
  // What each counts for beside its names. It holds a descriptor: this bounds
  // how many there are (1,024).
  static constexpr size_t kBytesEach = size_t{128} << 10;

  explicit InterruptedReadings(size_t most_bytes = kMostBytes)
      : most_bytes_(most_bytes) {}

  // Leaves `names` for the next request that needs those of `dir`.
  void Leave(int64_t dir, DirectoryNames names);
  // Takes out what a request left of `dir`, if one did.
  std::optional<DirectoryNames> Take(int64_t dir);
  // Whether a request left one of `dir`.
  bool Holds(int64_t dir) const;
  // `name` in `dir` changes. (Of a directory whose names change without end
  // and that nobody lists on, the reading is dropped at the bound too.)
  void Changed(int64_t dir, std::string_view name);
  // `dir` is gone, forgotten or closed.
  void Drop(int64_t dir);

  bool empty() const { return waiting_.empty(); }

 private:
  struct Waiting {
    int64_t dir;
    DirectoryNames names;
  };

  std::vector<Waiting>::iterator Find(int64_t dir);
  void KeepWithinBound();

  size_t most_bytes_;
  std::vector<Waiting> waiting_;  // the one left the longest ago first
};

}  // namespace dcfs

#endif  // DCFS_INTERRUPTED_READINGS_H_
