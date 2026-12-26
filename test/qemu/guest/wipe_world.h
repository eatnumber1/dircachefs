// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TEST_QEMU_GUEST_WIPE_WORLD_H_
#define DCFS_TEST_QEMU_GUEST_WIPE_WORLD_H_

#include <memory>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "test/qemu/guest/forget_harness.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {

// A real daemon (the checking build, whose counters the waits read) on a
// source, which can be stopped, have its cache deleted, and be started again.
class WipeWorld {
 public:
  // Starts the daemon on `source`, with its mount, its cache and its counters
  // in the directory `dir`, which is there.
  static absl::StatusOr<std::unique_ptr<WipeWorld>> Create(
      const std::string &dir, const std::string &source);

  std::string Source(std::string_view rel = "") const;
  std::string Mount(std::string_view rel = "") const;

  // Stops the daemon. In order (SIGTERM) it has ended every release first, so
  // the test holds nothing open; killed (SIGKILL) the test may hold files open.
  absl::Status Stop(StopHow how);
  // Deletes the cache: the database with its -wal and -shm.
  absl::Status WipeCache();
  absl::Status StartDaemon();

  // The three, the second if `wipe`.
  absl::Status Restart(StopHow how, bool wipe);

 private:
  WipeWorld(std::string dir, std::string source);

  std::string Counters() const;

  std::string dir_;
  std::string source_;
  absl_nullable std::unique_ptr<DcfsMount> mount_;
};

}  // namespace dcfs

#endif  // DCFS_TEST_QEMU_GUEST_WIPE_WORLD_H_
