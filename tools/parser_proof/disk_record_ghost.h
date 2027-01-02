// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a filesystem says that the disk has of a file, for the harness of the
// comparison (disk_record_stubs.cc).
#ifndef TOOLS_PARSER_PROOF_DISK_RECORD_GHOST_H_
#define TOOLS_PARSER_PROOF_DISK_RECORD_GHOST_H_

#include <cstdint>

namespace dcfs {

// chosen: a descriptor that nothing else has here.
inline constexpr int kRootFd = 1;
// chosen: an inode number that nothing else has here.
inline constexpr uint64_t kAskedIno = 300;

struct DiskRecordGhost {
  // Whether it is xfs that is asked, or btrfs.
  bool xfs = false;
  int asked = 0;
  // The failure of the call as it lies in memory (raw_answer.h, Inlined), if it
  // failed; and a btrfs that has no item of the inode.
  uintptr_t failed = 0;
  bool no_item = false;
  // What the disk has. The times are btrfs's alone.
  uint64_t size = 0;
  int64_t mtime_sec = 0;
  uint32_t mtime_nsec = 0;
  int64_t ctime_sec = 0;
  uint32_t ctime_nsec = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern DiskRecordGhost g_disk_record __asm__("proof_disk_record_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_DISK_RECORD_GHOST_H_
