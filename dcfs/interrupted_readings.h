// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The readings of directories' names that have not come to their end, each at
// the place where the next request goes on with it (formal/listing.tla, rule
// 4): a request reads one part. Without them the next would begin again, and a
// large directory's listing would never come to its end.
#ifndef DCFS_INTERRUPTED_READINGS_H_
#define DCFS_INTERRUPTED_READINGS_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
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

  // Whether the table let go of it while a request used it
  // (InterruptedReadings::Drop). It may lack a name that changed since, so
  // nothing of it may be recorded.
  bool is_dropped() const { return is_dropped_; }
  void MarkDropped() { is_dropped_ = true; }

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
  bool is_dropped_ = false;
};

// Those that wait for their next request and those that one uses, by the
// directory's inode id. A request owns the one that it uses, and the table
// knows of it until the request is done with it: a change of names while the
// request waits for the disk is noted in it too (formal/listing.tla,
// in_use_misses). Two requests of one directory have a reading each.
class InterruptedReadings {
 public:
  // Takes one that a request is done with out of the table.
  class EndUse {
   public:
    explicit EndUse(InterruptedReadings &readings) : readings_(&readings) {}
    void operator()(DirectoryNames *absl_nonnull names) const;

   private:
    InterruptedReadings *absl_nonnull readings_;
  };
  // One that a request uses. It goes before the table does.
  using InUse = std::unique_ptr<DirectoryNames, EndUse>;

  // The most memory that those that wait take together. The names of a
  // directory of three million files are as much. Past it the one that was left
  // the longest ago is dropped, and its directory is read from the start again.
  // The last one left stays, however many names it read, or a program that
  // lists a larger directory would not come to its end.
  static constexpr size_t kMostBytes = size_t{128} << 20;
  // What each counts for beside its names. It holds a descriptor: this bounds
  // how many there are (1,024).
  static constexpr size_t kBytesEach = size_t{128} << 10;

  explicit InterruptedReadings(size_t most_bytes = kMostBytes)
      : most_bytes_(most_bytes) {}
  // Those in use know where it is.
  InterruptedReadings(const InterruptedReadings &) = delete;
  InterruptedReadings(InterruptedReadings &&) = delete;
  InterruptedReadings &operator=(const InterruptedReadings &) = delete;
  InterruptedReadings &operator=(InterruptedReadings &&) = delete;
  ~InterruptedReadings() = default;

  // Begins a reading of `dir`, for the request that asks. Called before it
  // reads the first name.
  absl_nonnull InUse Begin(int64_t dir, DirectoryNames names);
  // Goes on with what a request left of `dir`: null if none did.
  absl_nullable InUse Take(int64_t dir);
  // Leaves `names`, which the request used, for the next one that needs those
  // of `dir`, unless it was dropped meanwhile.
  void Leave(int64_t dir, absl_nonnull InUse names);
  // The epoch at which the one that a request left of `dir` began, if one did.
  std::optional<int64_t> EpochOf(int64_t dir) const;
  // `name` in `dir` changes. (Of a directory whose names change without end
  // and that nobody lists on, the reading is dropped at the bound too.)
  void Changed(int64_t dir, std::string_view name);
  // `dir` is gone, forgotten or listed whole, or is to be read from the start.
  void Drop(int64_t dir);

  // Whether none waits.
  bool empty() const { return waiting_.empty(); }

 private:
  struct Waiting {
    int64_t dir;
    DirectoryNames names;
  };
  struct Used {
    int64_t dir;
    DirectoryNames *absl_nonnull names;
  };

  std::vector<Waiting>::iterator Find(int64_t dir);
  void KeepWithinBound();

  size_t most_bytes_;
  std::vector<Waiting> waiting_;  // the one left the longest ago first
  std::vector<Used> in_use_;
};

}  // namespace dcfs

#endif  // DCFS_INTERRUPTED_READINGS_H_
