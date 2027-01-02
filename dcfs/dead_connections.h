// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_DEAD_CONNECTIONS_H_
#define DCFS_DEAD_CONNECTIONS_H_

#include <cstdint>
#include <optional>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// Row F1630: the FUSE connections of earlier runs of this cache that live on,
// for which the start kept the files open when those runs ended
// (Context::dead_held), or every file (Context::files_unseen), until each has
// gone.
class DeadConnections {
 public:
  // `ctx` must outlive it.
  explicit DeadConnections(Context &ctx) : ctx_(ctx) {}

  // `connections`, that the start found alive (main.cc's LiveDeadConnections;
  // at least one), are each a directory in `fusectl` (dcfs's own fusectl mount,
  // which must outlive this; ConnectionLives). Called once, before dcfs serves;
  // watches for the goings if it can (Events). With no file kept (none was
  // open, or the machine rebooted: StartRun) and unless `names_wait` for them
  // too, nothing is tracked, and the connections' held_mounts rows go now.
  void Track(std::vector<DeadConnection> connections,
             const FileDescriptor &fusectl, bool names_wait);
  // This run's own connection's number, once mounted (main.cc): a tracked
  // dead connection that shows it has gone (ConnectionLives), and its
  // held_mounts row is this run's own.
  void NoteOwnConnection(uint32_t number) { own_connection_ = number; }
  // Readable when an entry of the fusectl mount went (IN_DELETE, which
  // Linux sends from 6.17 on and 6.12 does not: kernel_facts_fusectl_test).
  // Invalid when no connection is tracked or the watch could not be made.
  const FileDescriptor &Events() const { return events_; }
  // Whether one is still tracked, or a file kept for them.
  bool Tracked() const { return connections_dir_ != nullptr; }
  // Takes the queued events: they only wake the loop.
  void OnEvents();
  // Drops each tracked connection that is gone (ConnectionLives: one fstatat
  // each in the fusectl mount, no backing I/O; its held_mounts row too, unless
  // the number is now this run's). Whether that leaves none, so that LetGo is
  // to be called; false while nothing is tracked. No timer: a going is noticed
  // at the next wake-up.
  [[nodiscard]] bool TheLastHasGone() {
    return connections_dir_ != nullptr && LookAgain();
  }
  // DeadGone (formal/dcfs_steps.tla): lets each inode kept for them go, its
  // guard advanced, and closes it late (LateClose), unless this run `holds` it
  // now: its own last release or FORGET records it. One whose late close
  // failed stays, and TheLastHasGone says so again.
  void LetGo(Request &request, absl::FunctionRef<bool(InodeId)> holds)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

 private:
  bool LookAgain();

  Context &ctx_;
  // The connections still tracked, the fusectl mount they are looked up in
  // (null while none is), and the inotify descriptor that wakes the loop when
  // one may have gone.
  std::vector<DeadConnection> connections_;
  std::optional<uint32_t> own_connection_;
  const FileDescriptor *absl_nullable connections_dir_ = nullptr;
  FileDescriptor events_;
  // The kept inodes whose late close at the going has failed and been
  // logged: a failure again is not (each end check tries it again).
  absl::flat_hash_set<int64_t> late_close_warned_;
};

}  // namespace dcfs

#endif  // DCFS_DEAD_CONNECTIONS_H_
