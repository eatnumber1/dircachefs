// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_IN_PROCESS_MOUNT_H_
#define DCFS_TESTONLY_IN_PROCESS_MOUNT_H_

// A dcfs mount that a thread of the test serves, of a SOURCE that the daemon
// refuses for now: NFS. It is the daemon's start and session loop (main.cc)
// without what concerns the daemon: its lock files, signals and clean stop.

#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/notification.h"

namespace dcfs {

class InProcessMount {
 public:
  // Mounts `source` at the directory `mountpoint`, with a new cache at
  // `cache_db`.
  static absl::StatusOr<std::unique_ptr<InProcessMount>> Start(
      std::string source, std::string mountpoint, std::string cache_db);
  ~InProcessMount();
  InProcessMount(const InProcessMount &) = delete;
  InProcessMount &operator=(const InProcessMount &) = delete;
  InProcessMount(InProcessMount &&) = delete;
  InProcessMount &operator=(InProcessMount &&) = delete;

  // Unmounts, waits for the thread, and says how its loop ended.
  absl::Status Stop();

 private:
  explicit InProcessMount(std::string mountpoint)
      : mountpoint_(std::move(mountpoint)) {}

  std::string mountpoint_;
  absl::Notification up_;  // mounted, or ended without
  bool mounted_ = false;   // the thread's, read once `up_` is notified
  absl::Status served_;    // the thread's, read once it has ended
  std::thread thread_;
};

}  // namespace dcfs

#endif  // DCFS_TESTONLY_IN_PROCESS_MOUNT_H_
