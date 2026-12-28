// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TEST_QEMU_GUEST_WIPE_WORLD_H_
#define DCFS_TEST_QEMU_GUEST_WIPE_WORLD_H_

#include <fcntl.h>

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/forget_harness.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {

// A file handle of at most kMaxHandleBytes bytes.
class Handle {
 public:
  static absl::StatusOr<Handle> Of(const std::string &path);

  // What an open by the handle on the mount at `mount` gives: 0 or an errno.
  int OpenOn(const std::string &mount) const;

 private:
  static constexpr size_t kMaxHandleBytes = 128;

  Handle() = default;
  file_handle &get() { return *reinterpret_cast<file_handle *>(&buf_.front()); }
  const file_handle &get() const {
    return *reinterpret_cast<const file_handle *>(&buf_.front());
  }

  alignas(file_handle) std::array<unsigned char, sizeof(file_handle) +
                                                     kMaxHandleBytes> buf_ = {};
};

// Makes `dir`/src, a snapshot of a subvolume of btrfs that held the subvolumes
// s1/n and s2/n: in it they are btrfs's placeholders, empty directories
// (kernel_facts_btrfs_subvol_test,
// ASnapshotShowsAnEmptyPlaceholderForANestedSubvolume).
absl::Status MakeSourceWithPlaceholders(const std::string &dir);

// A real daemon (the checking build, whose counters the waits read) on a
// source, which can be stopped, have its cache deleted, and be started again.
class WipeWorld {
 public:
  // Starts the daemon on `source`, with its mount, its cache and its counters
  // in the directory `dir`, which is there, and the options `flags`
  // (MountSpec::flags).
  static absl::StatusOr<std::unique_ptr<WipeWorld>> Create(
      const std::string &dir, const std::string &source,
      std::vector<std::string> flags = {});

  std::string Source(std::string_view rel = "") const;
  std::string Mount(std::string_view rel = "") const;

  // Stops the daemon. In order (SIGTERM) it has ended every release first, so
  // the test holds nothing open; killed (SIGKILL) the test may hold files open.
  absl::Status Stop(StopHow how);
  // Deletes the cache: the database with its -wal and -shm.
  absl::Status WipeCache() const;
  absl::Status StartDaemon();
  // Where the cache is.
  std::string CacheDb() const;

  // The three, the second if `wipe`.
  absl::Status Restart(StopHow how, bool wipe);

 private:
  WipeWorld(std::string dir, std::string source,
            std::vector<std::string> flags);

  std::string Counters() const;

  std::string dir_;
  std::string source_;
  std::vector<std::string> flags_;
  absl_nullable std::unique_ptr<DaemonMount> mount_;
};

}  // namespace dcfs

#endif  // DCFS_TEST_QEMU_GUEST_WIPE_WORLD_H_
