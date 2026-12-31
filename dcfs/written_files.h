// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_WRITTEN_FILES_H_
#define DCFS_WRITTEN_FILES_H_

#include <linux/stat.h>

#include <cstddef>
#include <cstdint>
#include <optional>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/types/optional_ref.h"
#include "bedrock/fd.h"
#include "dcfs/change_clock.h"

namespace dcfs {

// DirCacheFS::written_: the inodes that had a writable open during a run and
// whose last FORGET has not come, each with the O_PATH descriptor held from
// its last close, if any (design.md, "mmap after close"; at most `max_held`
// hold one: review M-1). The entries and the count of those holding a
// descriptor are one thing: only Add, Hold, LoseName, Take and Clear change
// them, so that no caller can break it and no check counts them again. A
// change that an answer from the cache may show (whether a file has an entry,
// and gets a descriptor) takes a mark of the file (AnswerMark). Not
// thread-safe.
class WrittenFiles {
 public:
  // What a mapping may change of a file and a statx shows: its stores the
  // size (not past EOF, but the file may have been truncated or written
  // before), the blocks, mtime and ctime, and MADV_REMOVE's punch the set-id
  // bits of the mode too; and the access time, which the FORGET records with
  // them, and which remap_file_pages(2) of a mapping moves after the close: it
  // maps the file again (mm/mmap.c; its mmap calls file_accessed; row F3026).
  // Pinned: MappingFactsTest.AStoreChangesTheDataAndTheTimesOnly
  // Pinned: MappingFactsTest.AStoreIntoAHoleMovesTheBlocksTheMtimeAndTheCtime
  // Pinned: MappingFactsTest.RemoveRemovesTheCapabilityAndTheSetidBits
  // Pinned: MappingFactsTest.RemapFilePagesMovesTheAccessTime
  struct StoreFields {
    uint16_t mode = 0;
    uint64_t size = 0;
    uint64_t blocks = 0;
    struct statx_timestamp atime{};
    struct statx_timestamp mtime{};
    struct statx_timestamp ctime{};

    static StoreFields Of(const struct statx &stx);
    // Field by field; a timestamp's padding is not compared.
    friend bool operator==(const StoreFields &a, const StoreFields &b);
  };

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
  // The descriptor `id`'s entry holds, if it has one that holds one.
  absl::optional_ref<const FileDescriptor> HeldOf(int64_t id) const;
  // Calls `each` with every entry and whether it holds a descriptor.
  void ForEach(absl::FunctionRef<void(int64_t, bool)> each) const;

  // A writable open of `id`: gives it an entry that holds no descriptor, if
  // it has none, and forgets what a release read of it (NoteReleased).
  void Add(const AnswerMark &mark, int64_t id);
  // Notes what `id`'s last release read, or the phase 3 of a later mutation
  // of it, if it has an entry.
  void NoteReleased(int64_t id, const StoreFields &fields);
  // What NoteReleased noted for `id` since its entry's last Add, if anything.
  std::optional<StoreFields> ReleasedOf(int64_t id) const;
  // Gives `id`'s entry `fd`. A caller that has not checked what it needs
  // (an entry that holds none and lost no name, room under the cap: Contains,
  // Holds, LostAName, HasRoom) gets a FailedPrecondition naming what is
  // missing; nothing changes and `fd` is closed.
  absl::Status Hold(const AnswerMark &mark, int64_t id, FileDescriptor fd);
  // A name of `id`, with an entry or not, is about to go where that renames a
  // held file (BackingFilesystem::removal_renames_held_files): closes the
  // descriptor that its entry holds, if any, and Hold gives it none until its
  // Take. The kernel may have the file mapped with no request, on the name that
  // the removal gives it, and so any later descriptor may be on that one
  // (docs/design.md, "A removal").
  void LoseName(int64_t id);
  bool LostAName(int64_t id) const { return lost_a_name_.contains(id); }
  // `id` is forgotten, or gone: removes its entry and returns its descriptor,
  // if it held one.
  std::optional<FileDescriptor> Take(const AnswerMark &mark, int64_t id);
  // Removes every entry, closing the descriptors. `mark` names each.
  void Clear(const AnswerMark &mark);

 private:
  struct Entry {
    std::optional<FileDescriptor> fd;
    std::optional<StoreFields> released;
  };
  absl::flat_hash_map<int64_t, Entry> entries_;
  // Those that LoseName named since their last Take.
  absl::flat_hash_set<int64_t> lost_a_name_;
  size_t held_ = 0;
  const size_t max_held_;
};

}  // namespace dcfs

#endif  // DCFS_WRITTEN_FILES_H_
