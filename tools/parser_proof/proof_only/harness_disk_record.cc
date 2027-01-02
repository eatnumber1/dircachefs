// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the disk has of a file beside what the kernel shows of it
// (dcfs/backing_filesystem.cc:AskTheDisk, as it is), for crux-llvm, over the
// stubs of the two that are asked (disk_record_stubs.cc).
//
// Proved, for any stat, any state of the disk and any answer of the kernel:
// - one question is asked, of the filesystem's own kind, of the file's inode;
// - the disk has the same if the size is the same, and on btrfs the mtime and
//   the ctime too, to the nanosecond; else it differs;
// - a question that fails is an error with its errno, and a btrfs that has no
//   item of the inode is an error: never "the same".
//
// Not covered: what the filesystems answer after a write that failed, which
// FailedDataTest pins on the kernels; xfs's own record, of which the size is
// read (XfsSizeOnDisk).

#include <linux/stat.h>

#include <cstdint>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/backing_filesystem.h"
#include "tools/parser_proof/disk_record_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

// A descriptor of the number; it is never closed.
union Descriptor {
  explicit Descriptor(int fd) : number(fd) {}
  Descriptor(const Descriptor &) = delete;
  Descriptor &operator=(const Descriptor &) = delete;
  Descriptor(Descriptor &&) = delete;
  Descriptor &operator=(Descriptor &&) = delete;
  ~Descriptor() {}
  int number;
  FileDescriptor value;
};

void Prove() {
  DiskRecordGhost &disk = g_disk_record;
  disk.xfs = Either("xfs");
  disk.size = Any64("size");
  disk.mtime_sec = static_cast<int64_t>(Any64("mtime"));
  disk.mtime_nsec = Any32("mtime-nsec");
  disk.ctime_sec = static_cast<int64_t>(Any64("ctime"));
  disk.ctime_nsec = Any32("ctime-nsec");
  struct statx shown = {};
  shown.stx_ino = kAskedIno;
  shown.stx_size = Any64("shown-size");
  shown.stx_mtime.tv_sec = static_cast<int64_t>(Any64("shown-mtime"));
  shown.stx_mtime.tv_nsec = Any32("shown-mtime-nsec");
  shown.stx_ctime.tv_sec = static_cast<int64_t>(Any64("shown-ctime"));
  shown.stx_ctime.tv_nsec = Any32("shown-ctime-nsec");
  BackingFilesystem filesystem;
  filesystem.disk_record =
      disk.xfs ? DiskRecord::kXfsBulkstat : DiskRecord::kBtrfsItem;
  Descriptor root(kRootFd);

  absl::StatusOr<StatOnDisk> answer = AskTheDisk(filesystem, root.value, shown);

  Check(disk.asked == 1, "asked-once");
  Check(answer.ok() == (disk.failed == 0 && !disk.no_item), "answered");
#ifdef VACUITY_REFUSE
  Check(answer.ok(), "vacuity-refuse");
#endif
  bool same = disk.size == shown.stx_size;
  bool same_times = disk.mtime_sec == shown.stx_mtime.tv_sec &&
                    disk.mtime_nsec == shown.stx_mtime.tv_nsec &&
                    disk.ctime_sec == shown.stx_ctime.tv_sec &&
                    disk.ctime_nsec == shown.stx_ctime.tv_nsec;
  if (!disk.xfs) same = same && same_times;
  if (answer.ok()) {
    Check((*answer == StatOnDisk::kNotKnownToDiffer) == same, "what-it-has");
#ifdef VACUITY_ACCEPT
    Check(false, "vacuity-accept");
#endif
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
