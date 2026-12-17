// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What an O_DIRECT write to a btrfs file does to its ordered extents, pinned
// (docs/plan/notes/F1417-odirect-btrfs.md): before Linux 7.3 a checksummed
// file's write is done buffered, so the ordered extent it adds is a
// non-DIRECT one (from 7.3 it is a DIRECT one, below), and a NOCOW file's
// write is done direct. That is step 1 of the chain, the flags at add,
// and the only step the tests below check. Step 2, that the non-DIRECT
// extent completes in a workqueue after the write has returned, and step 3,
// that an O_DIRECT read meeting such an extent still live refuses direct I/O
// and reads through the page cache, are cited, not pinned (below).
// test/qemu/guest/per_open_flags_test.cc works around them by syncing
// between the write and the read.
//
// Citations are path:symbol in Linux v6.18. The checksummed file and the NOCOW
// one are on the test's own btrfs (vdb, test/qemu/BUILD.bazel
// "kernel_facts_btrfs_dio_test"), which nothing else writes.
//
// Why only the writes are pinned here, and not the read: a read reaches
// fs/btrfs/direct-io.c:lock_extent_direct, which answers -ENOTBLK for a live
// non-DIRECT ordered extent, only after mm/filemap.c:kiocb_write_and_wait has
// waited for the writeback of the range (fs/btrfs/file.c:btrfs_file_read_iter
// then reads through mm/filemap.c:filemap_read). Holding the ordered
// extent therefore holds the writeback its bio carries, and the read waits for
// that writeback before it can reach the -ENOTBLK; and once the writeback is
// done, the extent's own completion, which needs no device I/O
// (fs/btrfs/ordered-data.c:btrfs_finish_ordered_extent queues it to a
// workqueue, and fs/btrfs/inode.c:btrfs_finish_one_ordered joins the
// transaction and inserts the file extent item without one), is not held by a
// suspended device either. What is left between the writeback and the
// completion is the workqueue, which no test can hold without racing it: the
// note says that the run of the device-mapper design Main ruled on
// 2026-12-07, row F1417, which is said to have hung in that write-and-wait,
// was not recorded; the kernel-source argument above is what stands. Row F1428
// of docs/plan/followups/ holds the open step.

#include <fcntl.h>
#include <linux/fs.h>
#include <linux/magic.h>
#include <sys/statfs.h>
#include <sys/utsname.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/tracefs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;

constexpr std::string_view kInstance = "dcfs_btrfs_dio";
// The event of an ordered extent's creation
// (include/trace/events/btrfs.h:btrfs_ordered_extent_add).
constexpr std::string_view kAddEvent = "btrfs_ordered_extent_add: ";
// chosen: one page, within the cap that a read of trace_pipe puts on its
// count (TRACE_SEQ_BUFFER_SIZE in kernel/trace/trace.c:tracing_read_pipe,
// Linux v6.18).
constexpr size_t kPipeRead = 4096;

// The lines of the instance's trace_pipe that add an ordered extent. read(2)
// blocks until the ring buffer has an event
// (Documentation/trace/ftrace.rst, "trace_pipe").
class OrderedExtentEvents {
 public:
  absl::Status Open() {
    ASSIGN_OR_RETURN(
        pipe_,
        backing::BackingOpenat(DirFd::Cwd(),
                               TracefsPath(kInstance, "trace_pipe"), O_RDONLY));
    return absl::OkStatus();
  }

  void Close() { pipe_ = FileDescriptor(); }

  // The next line that adds an ordered extent of `ino` at `file_offset`.
  // Events of other files, such as those of the test's own setup, come first
  // and are skipped.
  absl::StatusOr<std::string> NextAdd(uint64_t ino, uint64_t file_offset) {
    std::string want =
        absl::StrCat(" ino=", ino, " file_offset=", file_offset, " ");
    while (true) {
      size_t end = pending_.find('\n');
      if (end != std::string::npos) {
        std::string line = pending_.substr(0, end);
        pending_.erase(0, end + 1);
        if (absl::StrContains(line, kAddEvent) &&
            absl::StrContains(line, want)) {
          return line;
        }
        continue;
      }
      std::array<char, kPipeRead> buf = {};
      ASSIGN_OR_RETURN(size_t n,
                       backing::BackingRead(pipe_, buf.data(), buf.size()));
      if (n == 0) return absl::InternalError("trace_pipe ended");
      pending_.append(buf.data(), n);
    }
  }

 private:
  FileDescriptor pipe_;
  std::string pending_;
};

// The ordered extent's flags as the event prints them, "REGULAR" or
// "REGULAR|DIRECT" (include/trace/events/btrfs.h:show_ordered_flags).
absl::StatusOr<std::string> EventFlags(std::string_view line) {
  size_t at = line.find(" flags=");
  if (at == std::string_view::npos) {
    return absl::InternalError(absl::StrCat("no flags in: ", line));
  }
  at += sizeof(" flags=") - 1;
  size_t end = line.find(" compress_type=", at);
  if (end == std::string_view::npos) {
    return absl::InternalError(absl::StrCat("no compress_type in: ", line));
  }
  return std::string(line.substr(at, end - at));
}

// Whether a kernel of release `release` (uname's) is Linux 7.3 or later,
// where e9b7b9d9e78e (v7.3-rc1) is.
bool BouncesChecksummedDirectWrites(std::string_view release) {
  constexpr int kMajor = 7;
  constexpr int kMinor = 3;
  std::vector<std::string_view> parts =
      absl::StrSplit(release, absl::ByAnyChar(".-"));
  int major = 0;
  int minor = 0;
  return parts.size() >= 2 && absl::SimpleAtoi(parts[0], &major) &&
         absl::SimpleAtoi(parts[1], &minor) &&
         (major > kMajor || (major == kMajor && minor >= kMinor));
}

// The file's inode as the event names it: insert_ordered_extent traces
// btrfs_ino, which is the object id stat(2) reports for a regular file
// (fs/btrfs/ordered-data.c:insert_ordered_extent, fs/btrfs/btrfs_inode.h,
// Linux v6.18).
absl::StatusOr<uint64_t> Ino(std::string_view path) {
  ASSIGN_OR_RETURN(
      struct stat st,
      backing::BackingFstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW));
  return st.st_ino;
}

class BtrfsDioFactsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(TestTmp()));
    ASSERT_EQ(static_cast<uint32_t>(fs.f_type), BTRFS_SUPER_MAGIC);
    ASSERT_THAT(NewInstance(kInstance), IsOk());
  }

  void TearDown() override {
    events_.Close();  // An open trace_pipe keeps the instance.
    RemoveInstance(kInstance);
  }

  // Enables the ordered-extent event and starts to record it. Called after
  // everything that writes the test's btrfs is done, so the first event of
  // one of the test's files is the one the test waits for.
  // Call it as ASSERT_NO_FATAL_FAILURE(RecordOrderedExtents()): a failed
  // enable must end the test, not leave it blocked in read(2) on trace_pipe.
  void RecordOrderedExtents() {
    ASSERT_THAT(events_.Open(), IsOk());
    ASSERT_THAT(
        Write(TracefsPath(kInstance,
                          "events/btrfs/btrfs_ordered_extent_add/enable"),
              "1"),
        IsOk());
  }

  OrderedExtentEvents events_;
};

// An O_DIRECT write to a checksummed file (the default) is done buffered
// before Linux 7.3 (fs/btrfs/direct-io.c:btrfs_direct_write, since
// 968f19c5b1b7, v6.15-rc1): the writeback adds the ordered extent
// (fs/btrfs/inode.c:cow_file_range) without BTRFS_ORDERED_DIRECT. From 7.3
// the write is direct, bounced for its checksum (e9b7b9d9e78e, v7.3-rc1), and
// the extent has it (btrfs_create_dio_extent; measured on 7.3.9:
// "REGULAR|DIRECT"). The kernel is told apart by its release, as
// kernel_facts_btrfs_drop_caches_test does.
TEST_F(BtrfsDioFactsTest, AChecksummedFilesDirectWriteAddsWhatItsKernelDoes) {
  constexpr std::string_view kName = "checksummed";
  std::string path = absl::StrCat(TestTmp(), "/", kName);
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      syscalls::open(path, O_CREAT | O_EXCL | O_RDWR | O_DIRECT, 0600));
  ASSERT_NO_FATAL_FAILURE(RecordOrderedExtents());
  ASSERT_OK_AND_ASSIGN(uint64_t ino, Ino(path));
  AlignedBuffer buf = MakeAlignedBuffer(kPage);

  ASSERT_THAT(backing::BackingPwrite(fd, buf.get(), kPage, 0),
              IsOkAndHolds(kPage));

  ASSERT_OK_AND_ASSIGN(std::string line, events_.NextAdd(ino, 0));
  ASSERT_OK_AND_ASSIGN(std::string flags, EventFlags(line));
  EXPECT_THAT(flags, HasSubstr("REGULAR"));
  ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());
  if (BouncesChecksummedDirectWrites(uts.release)) {
    EXPECT_THAT(flags, HasSubstr("DIRECT")) << uts.release << ": " << line;
  } else {
    EXPECT_THAT(flags, ::testing::Not(HasSubstr("DIRECT")))
        << uts.release << ": " << line;
  }
}

// A NOCOW file's O_DIRECT write is done direct: FS_NOCOW_FL on an empty
// regular file sets BTRFS_INODE_NODATASUM with BTRFS_INODE_NODATACOW
// (fs/btrfs/ioctl.c:btrfs_ioctl_setflags), so btrfs_direct_write does the
// write through iomap and the ordered extent it adds carries
// BTRFS_ORDERED_DIRECT (fs/btrfs/direct-io.c:btrfs_create_dio_extent).
TEST_F(BtrfsDioFactsTest, ADirectWriteToANocowFileAddsADirectOrderedExtent) {
  constexpr std::string_view kName = "nocow";
  std::string path = absl::StrCat(TestTmp(), "/", kName);
  {
    // The empty file, closed: the flag is set while it is still empty.
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor made,
        syscalls::open(path, O_CREAT | O_EXCL | O_WRONLY, 0600));
  }
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         backing::BackingOpenat(DirFd::Cwd(), path, O_RDONLY));
    unsigned int flags = FS_NOCOW_FL;
    ASSERT_THAT(backing::BackingIoctl(fd, FS_IOC_SETFLAGS, &flags), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       syscalls::open(path, O_RDWR | O_DIRECT));
  ASSERT_NO_FATAL_FAILURE(RecordOrderedExtents());
  ASSERT_OK_AND_ASSIGN(uint64_t ino, Ino(path));
  AlignedBuffer buf = MakeAlignedBuffer(kPage);

  ASSERT_THAT(backing::BackingPwrite(fd, buf.get(), kPage, 0),
              IsOkAndHolds(kPage));

  ASSERT_OK_AND_ASSIGN(std::string line, events_.NextAdd(ino, 0));
  ASSERT_OK_AND_ASSIGN(std::string flags, EventFlags(line));
  EXPECT_THAT(flags, HasSubstr("DIRECT")) << line;
}

}  // namespace
}  // namespace dcfs
