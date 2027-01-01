// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_PENDING_DELETES_H_
#define DCFS_PENDING_DELETES_H_

#include <cstdint>
#include <optional>

#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "bedrock/fd.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// The rows of removed objects that are still to be deleted, as the database
// refused the delete, or that may be, as nobody could read whether the object
// has a name left; each tried again at the next removal and at the stop
// (Retry). In memory alone: a crash loses them, and the next start then probes
// the rows, which are dirty (dcfs/backing.cc, ProbeRecoveredRows). Not
// thread-safe.
class PendingDeletes {
 public:
  // `ctx` must outlive it.
  explicit PendingDeletes(Context &ctx) : ctx_(ctx) {}

  // The database refused to delete the row of `id`, which is there. `held` is
  // the descriptor held on the object, if any: it may be all that keeps the
  // object, which the row's handle reaches until the retry, and a removed
  // record after it.
  void NoteRefused(InodeId id, std::optional<FileDescriptor> held);
  // One of the names of `id` is gone, and nobody could read the object since:
  // whether it has a name is read through `held` at the next Retry. Until then
  // `held` keeps the object for its row's handle.
  void NoteUnread(InodeId id, FileDescriptor held);
  // The refused delete of `id`, if there is one, is not to be tried again: it
  // has worked, or a link gave the object a name.
  void Drop(InodeId id);
  // The kernel's last FORGET of `id`: closes the descriptors held on it. A
  // refused delete stays.
  void Forgotten(InodeId id);

  // Reads the unread objects again, then tries the refused deletes again, each
  // once. `is_open` says whether a program has the object open: its last
  // release sees to the row. `retire` deletes the row and, once that worked,
  // calls Drop; it takes the descriptor only then.
  void Retry(
      Request &request, absl::FunctionRef<bool(InodeId)> is_open,
      absl::FunctionRef<absl::Status(InodeId, std::optional<FileDescriptor> &)>
          retire) ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

 private:
  // `fuse_gen` is the row's generation, -1 if it could not be read, which is no
  // row's: with no descriptor the object's inode number, and with it the
  // nodeid, may be another object's by the retry.
  struct Refused {
    std::optional<FileDescriptor> held;
    int64_t fuse_gen = -1;
  };

  // Whether the row of `id` is still the one whose delete was refused.
  bool IsRowOf(InodeId id, const Refused &refused);
  // Tries one again, unless the descriptor held on the object says that it has
  // a name again (a link behind dcfs), or cannot say: then it waits.
  void RetryRefused(
      Request &request, InodeId id,
      absl::FunctionRef<absl::Status(InodeId, std::optional<FileDescriptor> &)>
          retire) ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  Context &ctx_;
  absl::flat_hash_map<InodeId, Refused> refused_;
  absl::flat_hash_map<InodeId, FileDescriptor> unread_;
};

}  // namespace dcfs

#endif  // DCFS_PENDING_DELETES_H_
