// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SILLY_RENAMES_H_
#define DCFS_SILLY_RENAMES_H_
// Whether an NFS client has kept a removed file by a name of its own.
//
// If something on this machine still has the file, the client does not remove
// it: it renames it to .nfs and digits in the same directory, a silly rename,
// and removes that name once nothing has the file, at a moment that nobody is
// told of (fs/nfs/unlink.c). It counts these before it asks the server.
// Pinned: NfsFactsTest.TheSillyRenameCountSaysWhetherARemovalMadeANfsName

#include <cstdint>
#include <string_view>
#include <utility>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

// What the names that the client makes begin with (fs/nfs/unlink.c:
// SILLYNAME_PREFIX, the same in Linux v6.12, v6.18 and v7.3).
// Pinned: NfsFactsTest.TheSillyRenameCountSaysWhetherARemovalMadeANfsName
inline constexpr std::string_view kSillyNamePrefix = ".nfs";

// The count of silly renames of the one NFS mount in `mountstats`, the text of
// a /proc/PID/mountstats. An error if it has none, or shows its counts
// otherwise than Linux v6.12, v6.18 and v7.3 do.
// Pinned: NfsFactsTest.TheSillyRenameCountSaysWhetherARemovalMadeANfsName
absl::StatusOr<uint64_t> SillyRenamesIn(std::string_view mountstats);

class SillyRenames {
 public:
  // `mountstats` is one of a mount namespace that has SOURCE's file system and
  // no other of NFS (OpenMountStats, clone_source.h).
  static absl::StatusOr<SillyRenames> Make(FileDescriptor mountstats);

  // Whether the client may have made one since the last call, or since Make:
  // also if the count cannot be read.
  // Pinned: NfsCpusTest.TheSillyRenameCountIsSeenAtOnceOnAnotherCpu
  bool MayHaveMadeOne();

 private:
  SillyRenames(FileDescriptor mountstats, uint64_t count)
      : mountstats_(std::move(mountstats)), count_(count) {}

  FileDescriptor mountstats_;
  uint64_t count_ = 0;
};

}  // namespace dcfs

#endif  // DCFS_SILLY_RENAMES_H_
