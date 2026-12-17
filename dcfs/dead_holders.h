// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_DEAD_HOLDERS_H_
#define DCFS_DEAD_HOLDERS_H_

// The writable opens a dead dcfs mount of an earlier run still holds
// (F1555; docs/design.md, "Access times"). A passthrough write needs no
// daemon, so a process that held a file open for writing when that run
// stopped (or crashed) goes on changing the backing file. The next start
// finds those opens in /proc and adopts them as its own writable opens
// (DirCacheFS::Adopt), until their last close. What makes them findable
// is pinned by kernel_facts_dead_mount_test (FindTheWriterTest): an open
// file's fdinfo keeps its flags and its mount's id after the daemon is
// gone and after `umount -l`, and name_to_handle_at of /proc/PID/fd/N
// gives, without a FUSE request, the handle dcfs gave: the nodeid and its
// generation (fs/fuse/inode.c:fuse_encode_fh).

#include <sys/types.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// One dcfs mount of a run that may still hold writable opens: its mount
// id, as mountinfo's first field and fdinfo's mnt_id give it. A later mount
// may get the id again once this one is gone (no holder keeps it then); an
// open on that mount is told apart by its handle's generation, which must
// be the row's (DirCacheFS::Adopt: one chance in 2^32 that a FUSE handle of
// another dcfs matches, and adopting it only keeps a row unknown for a
// while).
struct HeldMount {
  uint64_t mount_id = 0;
  // Its FUSE connection's number: the minor of its device, and its
  // directory's name under /sys/fs/fuse/connections.
  uint32_t connection = 0;

  bool operator==(const HeldMount &) const = default;
};

// What /proc/PID/fdinfo/N says of where a file is open: its open flags and
// the mount id of its path (fs/proc/fd.c:seq_show's "flags:" in octal and
// "mnt_id:").
struct FdInfo {
  int flags = 0;
  uint64_t mnt_id = 0;
};

// The flags and mount id of `text`, an fdinfo file's contents.
// INVALID_ARGUMENT if either line is missing or not a number.
absl::StatusOr<FdInfo> ParseFdInfo(std::string_view text);

// The nodeid and generation of a FUSE file handle: `handle_type` and the
// handle's bytes, as name_to_handle_at(2) returned them. FUSE's encoding
// (fs/fuse/inode.c:fuse_encode_fh) is three 32-bit words, the nodeid's high
// and low halves and the generation, of type FILEID_INO64_GEN (0x81).
// INVALID_ARGUMENT for a handle of another shape.
struct FuseNode {
  uint64_t nodeid = 0;
  uint32_t generation = 0;
};
absl::StatusOr<FuseNode> ParseFuseHandle(int handle_type,
                                         std::string_view bytes);

// The reads of /proc the scan makes, one per method; the daemon's is
// ProcDir. Any of them may fail for an entry that vanished
// meanwhile (a process that exited, a descriptor it closed: ENOENT, ESRCH),
// which the scan skips.
class ProcReader {
 public:
  ProcReader() = default;
  ProcReader(const ProcReader &) = default;
  ProcReader &operator=(const ProcReader &) = default;
  ProcReader(ProcReader &&) = default;
  ProcReader &operator=(ProcReader &&) = default;
  virtual ~ProcReader() = default;
  // The process ids in /proc.
  virtual absl::StatusOr<std::vector<pid_t>> Pids() const = 0;
  // The descriptor numbers of process `pid` (/proc/PID/fd).
  virtual absl::StatusOr<std::vector<int>> Fds(pid_t pid) const = 0;
  // /proc/PID/fdinfo/FD's contents.
  virtual absl::StatusOr<std::string> FdInfoText(pid_t pid, int fd) const = 0;
  // The file handle of that file (name_to_handle_at with
  // AT_SYMLINK_FOLLOW: no FUSE request): its type and bytes.
  virtual absl::StatusOr<std::pair<int, std::string>> Handle(pid_t pid,
                                                             int fd) const = 0;
};

// The scan reads each descriptor's fdinfo first, which touches no
// filesystem but procfs (fs/proc/fd.c:seq_show reads the struct file under
// the files lock; only anon-inode files have a show_fdinfo, Linux v6.18),
// and goes through the /proc/PID/fd/N link only for a descriptor on a held
// mount. A walk through that link of another filesystem's file may do I/O
// and block: the jump makes complete_walk call d_weak_revalidate
// (fs/namei.c:complete_walk), which 9p answers from the server when its
// attributes are invalid (fs/9p/vfs_dentry.c:__v9fs_lookup_revalidate), and
// NFS with ESTALE for an unlinked file, which vfs_statx retries with
// LOOKUP_REVAL, a server round trip (fs/nfs/dir.c:nfs_lookup_verify_inode,
// fs/stat.c:vfs_statx). A hung server would hang the start.

// One writable open a dead mount holds: the process and descriptor that
// hold it, and the node it is open on.
struct DeadHolder {
  pid_t pid = 0;
  int fd = 0;
  FuseNode node;
};

// Every writable open (O_WRONLY or O_RDWR) on one of `mounts`, found
// through `proc`. An entry whose reads fail is skipped (one that vanished
// meanwhile is normal; any other failure is logged), and so is one whose
// handle is not a FUSE handle; only a failure to list /proc itself is an
// error.
absl::StatusOr<std::vector<DeadHolder>> FindDeadHolders(
    const ProcReader &proc, std::span<const HeldMount> mounts);

}  // namespace dcfs

#endif  // DCFS_DEAD_HOLDERS_H_
