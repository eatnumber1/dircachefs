// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Trims Bazel's disk cache (ac/ action results, cas/ blobs) to a budget of
// bytes on disk before CI saves it. An action is its ac/ entry and the cas/
// blobs it names (outputs, stdout, stderr, an output directory's tree and its
// files); its weight is their bytes on disk (st_blocks). Lightest actions are
// kept first, among equals the newest, while they fit (a shared blob counts
// once); every other entry and unnamed blob goes, an entry whose result
// or tree cannot be read in full too (its outputs are not known). Compiles,
// lint and test results survive; guest images go first. By mtime alone, run
// 50621104275 kept the last-written tests and images, and no Style hit of 1988.
#ifndef DCFS_TOOLS_TRIM_DISK_CACHE_H_
#define DCFS_TOOLS_TRIM_DISK_CACHE_H_

#include <cstdint>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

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
// may be missing) to at most `max_bytes` on disk. Nothing outside ac/ and cas/
// is read or deleted. An error is a file it could not read, stat or delete;
// the cache is then in no stated state, and the caller must not save it.
absl::StatusOr<TrimDiskCacheReport> TrimDiskCache(std::string_view directory,
                                                  int64_t max_bytes);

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
