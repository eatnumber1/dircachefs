// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Trims Bazel's disk cache (ac/ action results, cas/ blobs) to a budget of
// bytes on disk before CI saves it. An action is its ac/ entry and the cas/
// blobs it names; its weight is their bytes on disk (st_blocks). What the run
// used is kept first, and of that and of the rest the lightest, while it fits;
// an entry not readable in full goes (its outputs are not known). By mtime
// alone, run 50621104275 kept the last-written tests and images, and no Style
// hit of 1988; by weight alone, run 51184973690 kept 43,925 actions, of which
// a run hits some 10,700, and not the LLVM objects it had just compiled.
#ifndef DCFS_TOOLS_TRIM_DISK_CACHE_H_
#define DCFS_TOOLS_TRIM_DISK_CACHE_H_

#include <cstdint>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// Which actions a trim may keep: all, or a test's alone (one with an output
// under bazel-out/*/testlogs/), for a job that takes its builds from elsewhere.
enum class TrimDiskCacheKeeps : uint8_t { kAll, kTestResults };

// What a trim left and took.
struct TrimDiskCacheReport {
  // The bytes on disk of the files kept.
  int64_t kept_bytes = 0;
  int64_t kept_actions = 0;
  int64_t removed_actions = 0;
  // The ac/ entries and cas/ blobs deleted.
  int64_t removed_files = 0;
};

// Trims the disk cache at `directory` (a directory with ac/ and cas/, either
// may be missing) to at most `max_bytes` on disk, what was used since
// `used_since` (seconds from the epoch; the modification time, as
// TrimDiskCacheOlderThan's) before all else. Nothing outside ac/ and cas/
// is read or deleted. An error is a file it could not read, stat or delete;
// the cache is then in no stated state, and the caller must not save it.
absl::StatusOr<TrimDiskCacheReport> TrimDiskCache(
    std::string_view directory, int64_t max_bytes, int64_t used_since = 0,
    TrimDiskCacheKeeps keeps = TrimDiskCacheKeeps::kAll);

// Trims the disk cache at `directory` to what was used since `epoch_seconds`
// (seconds from the epoch): Bazel's disk cache sets an entry's modification
// time when it reads or writes it (a read of an ac/ entry also sets its
// blobs'), so what is older was neither read nor written by the build that
// began then. Removes the ac/ entries older than that, and those whose blobs
// are not all held; then every cas/ blob older than that which no kept
// entry names. An entry or blob of exactly `epoch_seconds` stays. The report's
// `kept_bytes` counts the blobs and entries kept, as TrimDiskCache's. The same
// errors, and the same rule that the caller must not save after one.
absl::StatusOr<TrimDiskCacheReport> TrimDiskCacheOlderThan(
    std::string_view directory, int64_t epoch_seconds);

}  // namespace dcfs

#endif  // DCFS_TOOLS_TRIM_DISK_CACHE_H_
