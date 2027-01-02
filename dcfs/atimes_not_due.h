// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_ATIMES_NOT_DUE_H_
#define DCFS_ATIMES_NOT_DUE_H_

#include <cstdint>
#include <optional>

#include "absl/base/attributes.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/sharded.h"

namespace dcfs {

// Rows whose access time was not due by the rule of relatime, so that a
// listing's later parts, and the reply to a READLINK, read no row for it
// (TouchAtime). Each part of the table keeps the last one alone, so it does not
// grow; one that it lost is read again. A part's mutex is held for a copy:
// never while the cache or the source is asked.
class AtimesNotDue {
 public:
  // What a note is of. It ends with any change of a row of the cache.
  struct Key {
    int64_t id = 0;       // the inode's number, which is never 0
    int64_t changes = 0;  // how many rows the cache had changed until then
  };

  // `atime` is in seconds: it is due once it is a day old.
  void Keep(const Key &key, int64_t atime) {
    Part &part = PartOf(key);
    absl::MutexLock lock(part.mutex);
    part.value = {.key = key, .atime = atime};
  }

  // The time kept with `key`, if it still is.
  std::optional<int64_t> Find(const Key &key) {
    Part &part = PartOf(key);
    absl::MutexLock lock(part.mutex);
    const Key &kept = part.value.key;
    if (kept.id != key.id || kept.changes != key.changes) return std::nullopt;
    return part.value.atime;
  }

 private:
  struct Note {
    Key key;
    int64_t atime = 0;
  };
  using Part = bedrock::Sharded<Note>::Shard;

  Part &PartOf(const Key &key) ABSL_ATTRIBUTE_LIFETIME_BOUND {
    return notes_.Of(static_cast<uint64_t>(key.id));
  }

  bedrock::Sharded<Note> notes_;
};

}  // namespace dcfs

#endif  // DCFS_ATIMES_NOT_DUE_H_
