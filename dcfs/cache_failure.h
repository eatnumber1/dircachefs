// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The record that the disk of a cache database failed a write or an fsync
// (sqlite3::Connection::StorageFailure), which ended its run. russ,
// 2026-12-28: "Just do an orderly emergency shutdown (leave a dangling mount so
// no writes go to the backing) and leave it for the administrator to fix."
//
// The kernel may go on showing what that disk never got, so on the same boot no
// start takes the database. After a reboot it is what a power loss leaves, and
// a start recovers it (formal/durability.tla). So the record is a file in
// /run/dcfs, which the disk that failed cannot refuse, and which is there
// exactly until the reboot.
#ifndef DCFS_CACHE_FAILURE_H_
#define DCFS_CACHE_FAILURE_H_

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

// What the record says besides that the disk failed.
struct CacheFailure {
  // The FUSE connections of the database's mounts that the run knew of, its
  // own among them (ListHeldMounts). nullopt: not known.
  std::optional<std::vector<uint32_t>> connections;
};

class CacheFailureRecord {
 public:
  // The record of the database at the canonical path `cache_db`, in `lock_dir`,
  // the daemons' directory (kDaemonLockDir, O_PATH).
  CacheFailureRecord(FileDescriptor lock_dir, std::string_view cache_db);

  // Makes it, over one that is there.
  absl::Status Write(const absl::Status &failure,
                     std::optional<std::span<const uint32_t>> connections);

  // Whether Write has made it.
  bool IsMade() const { return is_made_; }

  // What it says; nullopt if there is none.
  absl::StatusOr<std::optional<CacheFailure>> Read() const;

  // Removes it.
  absl::Status Remove();

  // Its path, for a message.
  std::string Path() const;

 private:
  FileDescriptor dir_;
  std::string cache_db_;
  std::string name_;
  bool is_made_ = false;
};

// Why a cache database whose disk failed is not used, and what to do: the end
// of a message that names `cache_db`.
std::string FailedCacheAdvice(std::string_view cache_db);

// Refuses (FailedPrecondition, saying what to do) to start over the database
// `cache_db`, open as `database`, that `record` says is of a disk that failed.
// An empty one is new: the administrator deleted the old one. It is taken, and
// the record removed, unless a mount of the old one still lives in `fusectl`,
// through which a program may write unseen (dcfs/held_mounts.h).
absl::Status RefuseFailedCache(CacheFailureRecord &record,
                               std::string_view cache_db,
                               const FileDescriptor &database,
                               const FileDescriptor &fusectl);

}  // namespace dcfs

#endif  // DCFS_CACHE_FAILURE_H_
