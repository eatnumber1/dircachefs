// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a program meets through a dcfs mount where the kernel, not dcfs, does
// the work: O_DIRECT, F_SETFL, RWF_NOAPPEND, inotify, a mapping's access time
// and a file capability on a passthrough file, and what fusectl keeps of a
// connection. The facts dcfs relies on natively are kernel_facts_test.cc's,
// which has no dcfs in it.
//
// The environment below mounts dcfs on /mnt over a directory of the test's
// disk (ext4, xfs and btrfs). Native() is a directory dcfs never touches: the
// "native" half of a differential test runs the same operations there, with
// dcfs out of the loop (docs/design.md, "Behave like the backing"). Kernel
// citations are path:symbol in Linux v7.3-rc7.
//
// Nothing here depends on timing. inotify queues an event in the syscall that
// causes it (fs/notify/inotify/inotify_fsnotify.c:inotify_handle_inode_event,
// called from the fsnotify call in the caller's context), so a queue read
// after the syscalls returned holds every event, in order. Page cache
// residency is read with mincore(2) on a mapping, which looks at the page
// cache without faulting a page in (mm/mincore.c:mincore_pte_range).

// <sys/uio.h> only includes this header, which defines struct iovec, with no
// `IWYU pragma: export` (glibc's sys/uio.h), so misc-include-cleaner
// (//tools:style_checks_test) rejects a use of the struct without it.
#include <asm-generic/ioctls.h>
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <linux/falloc.h>
#include <linux/fs.h>  // FS_IOC_*FLAGS, FS_IMMUTABLE_FL
#include <linux/magic.h>
#include <sys/inotify.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_*, MNT_DETACH)
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>
#include <sys/uio.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/proc_file.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/mount_dcfs.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_files.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr std::string_view kMnt = "/mnt";

// The log of the mount on kMnt, which the environment below starts.
absl::StatusOr<std::string> MountLog();

// The backing directory (on the test's disk, so on the file system under test)
// and, inside it, the directory dcfs never touches.
const std::string &Src() {
  static const absl::NoDestructor<std::string> kSrc(
      absl::StrCat(TestTmp(), "/src"));
  return *kSrc;
}
const std::string &Native() {
  static const absl::NoDestructor<std::string> kNative(
      absl::StrCat(Src(), "/native"));
  return *kNative;
}

// No proof: tried reusing space_calls. Its filesystem stub cannot observe
// which inode FUSE's file_modified and the backing's fallocate change.
TEST(FuseFallocateFactsTest, ARefusedHolePunchCanRemoveACapability) {
  constexpr uid_t kWriter = 1000;
  for (std::string_view dir : {std::string_view(Native()), kMnt}) {
    SCOPED_TRACE(dir);
    std::string path = Path(dir, "append_only_hole");
    ASSERT_THAT(WriteFile(path), IsOk());
    ASSERT_THAT(BackingFchownat(DirFd::kCwd, path, kWriter, kWriter, 0),
                IsOk());
    ASSERT_THAT(SetFileCapability(path), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor control,
                         syscalls::open(path, O_RDONLY));
    int flags = 0;
    ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(control, &flags), IsOk());
    int append = flags | FS_APPEND_FL;
    ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(control, &append), IsOk());
    absl::Cleanup clear = [&] {
      EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(control, &flags), IsOk());
    };
    EXPECT_THAT(
        InChild(
            [&]() -> absl::StatusOr<std::string> {
              ASSIGN_OR_RETURN(FileDescriptor fd,
                               syscalls::open(path, O_WRONLY | O_APPEND));
              return Outcome(BackingFallocate(
                  fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 0, kPage));
            },
            Identity{.uid = kWriter, .gid = kWriter, .groups = {}}),
        IsOkAndHolds("-1 EPERM"));
    EXPECT_EQ(Capability(path), dir == kMnt ? "ENODATA" : "cap");
  }
}

// No proof: tried reusing space_calls. Its stub has no btrfs hole map or VFS
// code to run a privilege change before consulting that map.
TEST(FuseFallocateFactsTest, PunchingAnExistingBtrfsHoleCanRemoveSetid) {
  ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(Native()));
  if (!std::cmp_equal(fs.f_type, BTRFS_SUPER_MAGIC)) return;
  constexpr mode_t kSetid = S_ISUID | S_ISGID;
  constexpr uid_t kWriter = 1000;
  for (std::string_view dir : {std::string_view(Native()), kMnt}) {
    SCOPED_TRACE(dir);
    std::string path = Path(dir, "existing_hole");
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd, CreateSparse(path, 0, 2 * kPage));
    ASSERT_THAT(BackingFchownat(DirFd::kCwd, path, kWriter, kWriter, 0),
                IsOk());
    ASSERT_THAT(BackingFchmod(fd, kSetid | 0755), IsOk());
    ASSERT_THAT(fd.Close(), IsOk());
    absl::StatusOr<std::string> punched = InChild(
        [&]() -> absl::StatusOr<std::string> {
          ASSIGN_OR_RETURN(FileDescriptor writer, syscalls::open(path, O_RDWR));
          constexpr int kPunchHole = FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE;
          return Outcome(BackingFallocate(writer, kPunchHole, 0, kPage));
        },
        Identity{.uid = kWriter, .gid = kWriter, .groups = {}});
    ASSERT_THAT(punched, IsOkAndHolds("0"));
    ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(path));
    EXPECT_EQ(st.st_mode & kSetid, dir == kMnt ? 0 : kSetid);
  }
}

// No proof: tried reusing space_calls. Its filesystem stub cannot establish
// which modes the built FUSE, ext4, xfs and btrfs accept.
TEST(FuseFallocateFactsTest, RangeEditingModesAreRejectedBeforeTheRequest) {
  ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(Native()));
  bool ext4 = fs.f_type == EXT4_SUPER_MAGIC;
  bool xfs = fs.f_type == XFS_SUPER_MAGIC;
  for (std::string_view dir : {std::string_view(Native()), kMnt}) {
    std::string path = Path(dir, "range_edit");
    // Three blocks: collapse and insert each need data beyond the range.
    ASSERT_THAT(WriteFile(path, std::string(3 * kPage, 'a')), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd, syscalls::open(path, O_RDWR));
    for (int mode : {FALLOC_FL_COLLAPSE_RANGE, FALLOC_FL_INSERT_RANGE,
                     FALLOC_FL_UNSHARE_RANGE}) {
      SCOPED_TRACE(absl::StrCat(dir, ", mode ", mode));
      bool supported = xfs || (ext4 && mode != FALLOC_FL_UNSHARE_RANGE);
      EXPECT_EQ(StatusToErrno(BackingFallocate(fd, mode, 0, kPage)),
                dir != kMnt && supported ? 0 : EOPNOTSUPP);
    }
  }
}

// No proof: tried reusing io_calls. It has no VFS ioctl dispatch or inode
// allocation count to observe before and after attribute refresh.
TEST(FuseAllocatedBytesFactsTest, FioqsizeUsesTheLastInodeBlockCount) {
  constexpr off_t kLength = 16 * kPage;
  ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(Native()));
  for (std::string_view dir : {std::string_view(Native()), kMnt}) {
    SCOPED_TRACE(dir);
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         CreateSparse(Path(dir, "allocated_bytes"), 0, 0));
    ASSERT_THAT(BackingFallocate(fd, 0, 0, kLength), IsOk());
    loff_t bytes = -1;
    ASSERT_THAT(BackingIoctl(fd, FIOQSIZE, &bytes), IsOk());
    EXPECT_EQ(bytes, dir == kMnt || fs.f_type == XFS_SUPER_MAGIC ? 0 : kLength);
    // stat refreshes the FUSE inode. Punching the blocks then invalidates
    // the attribute timeout, without refreshing the inode read by FIOQSIZE.
    ASSERT_THAT(BackingFstat(fd), IsOk());
    constexpr int kPunchHole = FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE;
    ASSERT_THAT(BackingFallocate(fd, kPunchHole, 0, kLength), IsOk());
    ASSERT_THAT(BackingIoctl(fd, FIOQSIZE, &bytes), IsOk());
    EXPECT_EQ(bytes, dir == kMnt ? kLength : 0);
  }
}

// ---------------------------------------------------------------------------
// O_DIRECT on a passthrough open
//
// The kernel opens a backing file of its own for every FUSE open, with the
// caller's open flags:
//   fs/fuse/passthrough.c:fuse_passthrough_open
//                               backing_file_open(file, file->f_flags, ...)
//   fs/backing-file.c:backing_file_open
//                               alloc_empty_backing_file(flags, ...),
//                               then vfs_open on the backing path
// so an O_DIRECT open of the FUSE file is an O_DIRECT open of the backing
// file. Every read and write then goes through vfs_iter_read/vfs_iter_write
// on it (fs/backing-file.c:backing_file_read_iter, backing_file_write_iter),
// which builds its kiocb from that file's f_flags (init_sync_kiocb,
// include/linux/fs.h) and so is direct. FUSE does not see the I/O at all:
// fuse_file_write_iter sends a passthrough file to fuse_passthrough_write_iter
// (fs/fuse/file.c:fuse_file_write_iter).
// ---------------------------------------------------------------------------

// The steps of a direct I/O session on `dir`/`name`, as text, so that the same
// steps on the backing without dcfs and through the mount compare equal.
absl::StatusOr<std::vector<std::string>> DirectIoSession(
    std::string_view dir, std::string_view name) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(Path(dir, name),
                                  O_CREAT | O_EXCL | O_RDWR | O_DIRECT, 0600));
  // chosen: a length that is not a whole number of blocks, so O_DIRECT refuses
  // it on ext4 and xfs (BehavesLikeTheBacking says which).
  constexpr size_t kUnalignedBytes = 100;
  AlignedBuffer out = MakeAlignedBuffer(2 * kPage);
  AlignedBuffer in = MakeAlignedBuffer(2 * kPage);
  std::ranges::fill(SpanOf(in.get(), 2 * kPage), 0);
  std::vector<std::string> steps;
  steps.push_back(
      absl::StrCat("pwrite 8192 at 0: ",
                   Outcome(BackingPwrite(fd, out.get(), 2 * kPage, 0))));
  steps.push_back(absl::StrCat(
      "pread 8192 at 0: ", Outcome(BackingPread(fd, in.get(), 2 * kPage, 0))));
  steps.push_back(
      absl::StrCat("read back equals written: ",
                   YesNo(std::ranges::equal(SpanOf(in.get(), 2 * kPage),
                                            SpanOf(out.get(), 2 * kPage)))));
  steps.push_back(absl::StrCat(
      "pwrite 4096 at 1: ", Outcome(BackingPwrite(fd, out.get(), kPage, 1))));
  steps.push_back(
      absl::StrCat("pwrite 100 at 0: ",
                   Outcome(BackingPwrite(fd, out.get(), kUnalignedBytes, 0))));
  steps.push_back(absl::StrCat(
      "pwrite 4096 from an unaligned buffer at 0: ",
      Outcome(BackingPwrite(fd, &SpanOf(out.get(), 2 * kPage)[1], kPage, 0))));
  steps.push_back(
      absl::StrCat("pread 100 at 0: ",
                   Outcome(BackingPread(fd, in.get(), kUnalignedBytes, 0))));
  steps.push_back(absl::StrCat("pread 4096 at 1: ",
                               Outcome(BackingPread(fd, in.get(), kPage, 1))));
  return steps;
}

TEST(ODirectPassthroughTest, BehavesLikeTheBacking) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                       DirectIoSession(Native(), "dio_match"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> mounted,
                       DirectIoSession(kMnt, "dio_match"));
  ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(Src()));
  // The backing's own answers, so that agreement between the two cannot be
  // two failures alike. Aligned I/O works on all three file systems. An
  // offset, a length or a buffer that is not aligned is EINVAL on ext4 and
  // xfs (both use iomap: fs/iomap/direct-io.c:iomap_dio_bio_iter,
  // "(pos | length) & (alignment - 1)" -> -EINVAL; ext4's own
  // fs/ext4/file.c:ext4_should_use_dio, accepts every alignment for a
  // plain file because fs/ext4/inode.c:ext4_dio_alignment says 1), but
  // not on btrfs, which sees the unaligned request first and does it as a
  // buffered one (fs/btrfs/direct-io.c:check_direct_IO -> goto
  // buffered), so there it succeeds.
  if (static_cast<uint32_t>(fs.f_type) == BTRFS_SUPER_MAGIC) {
    EXPECT_THAT(native,
                ElementsAre("pwrite 8192 at 0: 8192", "pread 8192 at 0: 8192",
                            "read back equals written: yes",
                            "pwrite 4096 at 1: 4096", "pwrite 100 at 0: 100",
                            "pwrite 4096 from an unaligned buffer at 0: 4096",
                            "pread 100 at 0: 100", "pread 4096 at 1: 4096"));
  } else {
    EXPECT_THAT(
        native,
        ElementsAre("pwrite 8192 at 0: 8192", "pread 8192 at 0: 8192",
                    "read back equals written: yes",
                    "pwrite 4096 at 1: -1 EINVAL", "pwrite 100 at 0: -1 EINVAL",
                    "pwrite 4096 from an unaligned buffer at 0: -1 EINVAL",
                    "pread 100 at 0: -1 EINVAL", "pread 4096 at 1: -1 EINVAL"));
  }
  EXPECT_EQ(mounted, native);
}

// The pages of `backing_dir`/`name` that are in the page cache after an
// O_DIRECT write of 16 pages to `dir`/`name`, and after a direct read of them
// that follows the write's fdatasync.
//
// The fdatasync keeps the read direct on btrfs before 7.3: there a checksummed
// file's O_DIRECT write is a buffered one whose ordered extent completes after
// the call returns, and a direct read in that gap goes through the page cache
// (fs/btrfs/direct-io.c:btrfs_direct_write, :lock_extent_direct; the account
// and the measurements are in dcfs(8), "O_DIRECT is direct, with gaps").
absl::StatusOr<std::vector<std::string>> DirectPagesAfterWriteAndRead(
    std::string_view dir, std::string_view backing_dir, std::string_view name) {
  constexpr size_t kSize = 16 * kPage;
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   CreateSparse(Path(dir, name), O_DIRECT, kSize));
  AlignedBuffer buf = MakeAlignedBuffer(kSize);
  std::vector<std::string> steps;
  steps.push_back(absl::StrCat(
      "pwrite: ", Outcome(BackingPwrite(fd, buf.get(), kSize, 0))));
  ASSIGN_OR_RETURN(size_t after_write,
                   ResidentPages(Path(backing_dir, name), kSize));
  steps.push_back(absl::StrCat("pages after the write: ", after_write));
  RETURN_IF_ERROR(BackingFdatasync(fd));
  steps.push_back(
      absl::StrCat("pread: ", Outcome(BackingPread(fd, buf.get(), kSize, 0))));
  ASSIGN_OR_RETURN(size_t after_read,
                   ResidentPages(Path(backing_dir, name), kSize));
  steps.push_back(absl::StrCat("pages after the read: ", after_read));
  return steps;
}

TEST(ODirectPassthroughTest, WritesAndReadsBypassTheBackingPageCache) {
  // A file that was never read buffered has no page of it in the page cache.
  // Written with O_DIRECT through the mount, it has none after the write and
  // none after a direct read either: the kernel did the I/O on the backing
  // file with O_DIRECT (see above), not through the cache. The same steps on
  // the backing without dcfs give the same answer, and it is that answer the
  // test pins: no page in the cache, on every file system and kernel tested.
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> native,
      DirectPagesAfterWriteAndRead(Native(), Native(), "dio_bypass"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> mounted,
                       DirectPagesAfterWriteAndRead(kMnt, Src(), "dio_bypass"));
  EXPECT_THAT(native, ElementsAre("pwrite: 65536", "pages after the write: 0",
                                  "pread: 65536", "pages after the read: 0"));
  EXPECT_EQ(mounted, native);
}

TEST(ODirectPassthroughTest, TheProbeSeesABufferedWrite) {
  // The control for the test above: the same sequence without O_DIRECT leaves
  // every written page in the backing file's page cache, so a zero there is
  // the absence of pages and not a probe that cannot see them. (A passthrough
  // buffered write is a buffered write on the backing file:
  // fs/backing-file.c:backing_file_write_iter, vfs_iter_write.)
  constexpr size_t kSize = 16 * kPage;
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       CreateSparse(Path(kMnt, "dio_control"), 0, kSize));
  absl::FixedArray<char> data(kSize, 'x');
  EXPECT_THAT(BackingPwrite(fd, data.data(), kSize, 0), IsOkAndHolds(kSize));
  EXPECT_THAT(ResidentPages(Path(Src(), "dio_control"), kSize),
              IsOkAndHolds(kSize / kPage));
}

// ---------------------------------------------------------------------------
// fcntl(F_SETFL) on a passthrough file
//
// F_SETFL changes the FUSE file's f_flags only: O_DIRECT is in SETFL_MASK
// (fs/fcntl.c) and fs/fcntl.c:setfl assigns `filp->f_flags` of the
// file the caller holds. The per-open backing file keeps the flags it was
// opened with (fs/fuse/passthrough.c:fuse_passthrough_open), and what the
// backing file's I/O takes from the FUSE file's kiocb is BACKING_IOCB_MASK,
// which leaves out IOCB_DIRECT (fs/backing-file.c: IOCB_NOWAIT | IOCB_HIPRI |
// IOCB_DSYNC | IOCB_SYNC | IOCB_APPEND). So O_DIRECT cleared with F_SETFL does
// not make the backing I/O buffered. On the backing without dcfs, F_SETFL
// changes the file the I/O uses, and the I/O follows.
//
// This pins a kernel quirk, not a goal: dcfs would want the backing to follow
// the flag (docs/plan/notes/kernel-patches.md). The test fails the day
// upstream propagates the change; the pin then flips to "the mount equals
// native" and the comment with it.
// ---------------------------------------------------------------------------

// Opens `dir`/`name` with O_DIRECT, clears the flag with F_SETFL, writes 16
// aligned pages, and returns what the file's flags say and how many of the
// pages are in the page cache of the file on the backing (`backing_dir`/`name`,
// the same file when there is no dcfs).
absl::StatusOr<std::vector<std::string>> ClearODirect(
    std::string_view dir, std::string_view backing_dir, std::string_view name) {
  constexpr size_t kSize = 16 * kPage;
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   CreateSparse(Path(dir, name), O_DIRECT, kSize));
  std::vector<std::string> steps;
  ASSIGN_OR_RETURN(int flags, syscalls::fcntl<F_GETFL>(fd));
  steps.push_back(
      absl::StrCat("opened with O_DIRECT: ", YesNo((flags & O_DIRECT) != 0)));
  steps.push_back(
      absl::StrCat("F_SETFL without O_DIRECT: ",
                   Outcome(syscalls::fcntl<F_SETFL>(fd, flags & ~O_DIRECT))));
  ASSIGN_OR_RETURN(int after, syscalls::fcntl<F_GETFL>(fd));
  steps.push_back(
      absl::StrCat("F_GETFL has O_DIRECT: ", YesNo((after & O_DIRECT) != 0)));
  AlignedBuffer buf = MakeAlignedBuffer(kSize);
  steps.push_back(absl::StrCat(
      "pwrite 16 pages: ", Outcome(BackingPwrite(fd, buf.get(), kSize, 0))));
  ASSIGN_OR_RETURN(size_t resident,
                   ResidentPages(Path(backing_dir, name), kSize));
  steps.push_back(
      absl::StrCat("pages of it in the backing's page cache: ", resident));
  return steps;
}

TEST(ODirectSetflTest, ClearingItLeavesTheBackingFileDirect) {
  // Without dcfs the write that follows the F_SETFL is buffered: all 16 pages
  // are in the cache. Through the mount the FUSE file says it is buffered and
  // the backing file is still direct: none are.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                       ClearODirect(Native(), Native(), "setfl_clear"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> mounted,
                       ClearODirect(kMnt, Src(), "setfl_clear"));
  EXPECT_THAT(
      native,
      ElementsAre("opened with O_DIRECT: yes", "F_SETFL without O_DIRECT: 0",
                  "F_GETFL has O_DIRECT: no", "pwrite 16 pages: 65536",
                  "pages of it in the backing's page cache: 16"));
  EXPECT_THAT(
      mounted,
      ElementsAre("opened with O_DIRECT: yes", "F_SETFL without O_DIRECT: 0",
                  "F_GETFL has O_DIRECT: no", "pwrite 16 pages: 65536",
                  "pages of it in the backing's page cache: 0"));
}

// ---------------------------------------------------------------------------
// RWF_NOAPPEND on a passthrough open (F3065)
//
// pwritev2(2) with RWF_NOAPPEND on an O_APPEND descriptor writes at the
// offset it is given, or fails with EPERM on an append-only inode, whatever
// the offset (include/linux/fs.h:kiocb_set_rw_flags, Linux v6.12 and v6.18);
// musl 1.2.6's pwrite is such a call. No file system refuses the flag
// (kiocb_set_rw_flags is the only place that looks at it, and none of fs/ext4,
// fs/xfs, fs/btrfs, fs/nfs or fs/fuse names it, v6.18), and from 6.9 none
// answers EOPNOTSUPP for it, so dcfs's one answer to look for is that EPERM.
// On a passthrough open the kernel checks the FUSE inode, never append-only,
// and writes through its own O_APPEND backing file
// (fs/backing-file.c:backing_file_write_iter). Stable 6.18.66 (dcd0f4b14395,
// "backing-file: pass RWF_NOAPPEND to synchronous writes") keeps the flag
// there, where 6.18.65 and v6.18 dropped it and appended; the guest's 6.18.68
// has it, and these tests fail on a kernel that does not. An append-only
// backing inode refuses the write with EPERM there too (stable 4a70894450cb).
// ---------------------------------------------------------------------------

// Creates `dir`/`name` holding "append to me\n" and, when `append_only`, sets
// FS_APPEND_FL on it before opening it O_APPEND; removes the flag on return.
// Then writes ten bytes at offset 0 and one at the end of the file with
// pwritev2(RWF_NOAPPEND), then one with write(2), all through that O_APPEND
// descriptor, and returns each call's outcome and the backing file's
// contents (`backing_dir`/`name`) after each.
absl::StatusOr<std::vector<std::string>> NoAppendSession(
    std::string_view dir, std::string_view backing_dir, std::string_view name,
    bool append_only) {
  constexpr std::string_view kBefore = "append to me\n";
  std::string backing_path = Path(backing_dir, name);
  RETURN_IF_ERROR(WriteStringToFile(Path(dir, name), kBefore));
  ASSIGN_OR_RETURN(FileDescriptor raw,
                   BackingOpenat(DirFd::kCwd, backing_path, O_RDONLY));
  int flags = 0;
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETFLAGS>(raw, &flags).status());
  // The flags as they were, so that the test's directory can be removed;
  // declared before the change it undoes.
  absl::Cleanup restore = [&] {
    if (append_only) {
      EXPECT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(raw, &flags).status(), IsOk());
    }
  };
  if (append_only) {
    int with_append = flags | FS_APPEND_FL;
    RETURN_IF_ERROR(BackingIoctl<FS_IOC_SETFLAGS>(raw, &with_append).status());
  }
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, Path(dir, name), O_WRONLY | O_APPEND));
  std::vector<std::string> steps;
  auto contents = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(std::string got, ReadFileToString(backing_path));
    steps.push_back(absl::StrCat("contents: ", absl::CEscape(got)));
    return absl::OkStatus();
  };
  auto unappended = [&](std::string data, off_t offset) -> absl::Status {
    struct iovec iov = {.iov_base = data.data(), .iov_len = data.size()};
    steps.push_back(absl::StrCat(
        "pwritev2 RWF_NOAPPEND ", data.size(), " at ", offset, ": ",
        Outcome(
            BackingPwritev2(fd, std::span(&iov, 1), offset, RWF_NOAPPEND))));
    return contents();
  };
  RETURN_IF_ERROR(unappended(std::string(10, 'a'), 0));
  RETURN_IF_ERROR(unappended("b", static_cast<off_t>(kBefore.size())));
  steps.push_back(absl::StrCat("write 1: ", Outcome(BackingWrite(fd, "c", 1))));
  RETURN_IF_ERROR(contents());
  return steps;
}

// The mount's log says the kernel granted passthrough, so the writes through
// it below can be passthrough writes (dcfs/dir_cache_fs.cc:DirCacheFS::Init
// logs it; the environment runs dcfs with stderrthreshold=0).
void ExpectPassthroughGranted() {
  ASSERT_OK_AND_ASSIGN(std::string log, MountLog());
  EXPECT_THAT(log, HasSubstr("FUSE_PASSTHROUGH granted"));
}

// The size of the mount's log now, for ExpectNoWriteReachedDcfs.
absl::StatusOr<size_t> LogSize() {
  ASSIGN_OR_RETURN(std::string log, MountLog());
  return log.size();
}

// Since the mount's log was `from` bytes long, dcfs served opens and no WRITE:
// the kernel wrote through each open's backing file itself. The environment
// logs every request (vmodule=fuse_dispatch=2, dcfs/fuse_dispatch.cc:
// LogRequest); the opens show that it did.
void ExpectNoWriteReachedDcfs(size_t from) {
  ASSERT_OK_AND_ASSIGN(std::string log, MountLog());
  ASSERT_LE(from, log.size());
  std::string_view since = std::string_view(log).substr(from);
  EXPECT_THAT(since, HasSubstr("Open(ino="));
  EXPECT_THAT(since, Not(HasSubstr("Write(ino=")));
}

TEST(NoAppendPassthroughTest, AWriteLandsAtItsOffsetAsNatively) {
  ExpectPassthroughGranted();
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> native,
      NoAppendSession(Native(), Native(), "noappend", /*append_only=*/false));
  ASSERT_OK_AND_ASSIGN(size_t log_before, LogSize());
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> mounted,
      NoAppendSession(kMnt, Src(), "noappend", /*append_only=*/false));
  ExpectNoWriteReachedDcfs(log_before);
  EXPECT_THAT(native, ElementsAre("pwritev2 RWF_NOAPPEND 10 at 0: 10",
                                  "contents: aaaaaaaaaame\\n",
                                  "pwritev2 RWF_NOAPPEND 1 at 13: 1",
                                  "contents: aaaaaaaaaame\\nb", "write 1: 1",
                                  "contents: aaaaaaaaaame\\nbc"));
  EXPECT_EQ(mounted, native);
}

TEST(NoAppendPassthroughTest, AnAppendOnlyFileRefusesItAsNatively) {
  // EPERM at the end of the file too: the kernel refuses the flag on an
  // append-only inode whatever the offset. A plain append succeeds. Through
  // the mount the refusal is backing_file_write_iter's; dcfs's own write,
  // which these writes never reach, refuses the write at 0 and appends the
  // one at the end of the file (dcfs/dir_cache_fs_test.cc, the test of a
  // write off the end of an append-only file).
  ExpectPassthroughGranted();
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                       NoAppendSession(Native(), Native(), "noappend_a",
                                       /*append_only=*/true));
  ASSERT_OK_AND_ASSIGN(size_t log_before, LogSize());
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> mounted,
      NoAppendSession(kMnt, Src(), "noappend_a", /*append_only=*/true));
  ExpectNoWriteReachedDcfs(log_before);
  EXPECT_THAT(native, ElementsAre("pwritev2 RWF_NOAPPEND 10 at 0: -1 EPERM",
                                  "contents: append to me\\n",
                                  "pwritev2 RWF_NOAPPEND 1 at 13: -1 EPERM",
                                  "contents: append to me\\n", "write 1: 1",
                                  "contents: append to me\\nc"));
  EXPECT_EQ(mounted, native);
}

// ---------------------------------------------------------------------------
// inotify
// ---------------------------------------------------------------------------

constexpr uint32_t kDirEvents =
    IN_CREATE | IN_DELETE | IN_MODIFY | IN_ATTRIB | IN_MOVED_FROM | IN_MOVED_TO;

// The operations whose events the first inotify test compares, in `dir`.
absl::Status ChangeTree(std::string_view dir) {
  std::string f = Path(dir, "f");
  std::string g = Path(dir, "g");
  std::string d = Path(dir, "d");
  {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     syscalls::open(f, O_CREAT | O_WRONLY, 0644));
    RETURN_IF_ERROR(BackingWrite(fd, "hello", 5).status());
  }
  RETURN_IF_ERROR(syscalls::chmod(f, 0600));
  RETURN_IF_ERROR(syscalls::mkdir(d, 0755));
  RETURN_IF_ERROR(syscalls::rename(f, g));
  RETURN_IF_ERROR(syscalls::unlink(g));
  return syscalls::rmdir(d);
}

TEST(InotifyTest, SeesChangesMadeThroughTheMount) {
  // Every one of these goes through a vfs_* function that calls fsnotify
  // itself, above the file system, so a FUSE file system gets the events with
  // no code of its own: create (fs/namei.c: fsnotify_create in the
  // atomic_open path FUSE takes, and in vfs_create), write (fs/read_write.c:
  // vfs_write, fsnotify_modify), chmod (fs/attr.c:notify_change,
  // fsnotify_change), mkdir (fsnotify_mkdir), rename
  // (fsnotify_move, one per direction), unlink
  // (fsnotify_unlink) and rmdir (d_delete_notify). The same operations
  // in /src/native, with dcfs out of the loop, give the events a user of the
  // backing gets, and the mount gives the same ones.
  ASSERT_OK_AND_ASSIGN(Notifier native, Notifier::Create());
  ASSERT_THAT(native.Watch(Native(), kDirEvents), IsOk());
  ASSERT_OK_AND_ASSIGN(Notifier mounted, Notifier::Create());
  ASSERT_THAT(mounted.Watch(kMnt, kDirEvents), IsOk());
  ASSERT_THAT(ChangeTree(Native()), IsOk());
  ASSERT_THAT(ChangeTree(kMnt), IsOk());

  ASSERT_OK_AND_ASSIGN(std::vector<Notifier::Event> native_events,
                       native.Drain());
  ASSERT_OK_AND_ASSIGN(std::vector<Notifier::Event> mounted_events,
                       mounted.Drain());
  EXPECT_THAT(
      Notifier::Text(native_events),
      ElementsAre("create f", "modify f", "attrib f", "create dir d",
                  "moved_from f", "moved_to g", "delete g", "delete dir d"));
  EXPECT_EQ(Notifier::Text(mounted_events), Notifier::Text(native_events));

  // The rename's two events carry one cookie, which pairs them.
  ASSERT_EQ(mounted_events.size(), 8u);
  EXPECT_NE(mounted_events[4].cookie, 0u);
  EXPECT_EQ(mounted_events[4].cookie, mounted_events[5].cookie);
}

TEST(InotifyTest, APassthroughWriteRaisesModifyOnTheMountAndOnTheBacking) {
  // One write(2) on a passthrough file raises IN_MODIFY twice, on two inodes:
  // vfs_write on the FUSE file (fs/read_write.c:vfs_write, fsnotify_modify)
  // and, inside the kernel's passthrough write, vfs_iter_write on the backing
  // file (fs/read_write.c:vfs_iter_write, fsnotify_modify; called from
  // fs/backing-file.c:backing_file_write_iter). The backing file is not
  // silenced for it: only the permission events are off (fs/file_table.c sets
  // FMODE_NONOTIFY_PERM on every file, backing ones included, and nothing there
  // turns modify off).
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor created,
                         CreateSparse(Path(kMnt, "watched"), 0, 0));
  }
  ASSERT_OK_AND_ASSIGN(Notifier mount_watch, Notifier::Create());
  ASSERT_THAT(mount_watch.Watch(Path(kMnt, "watched"), IN_MODIFY), IsOk());
  ASSERT_OK_AND_ASSIGN(Notifier backing_watch, Notifier::Create());
  ASSERT_THAT(backing_watch.Watch(Path(Src(), "watched"), IN_MODIFY), IsOk());

  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       syscalls::open(Path(kMnt, "watched"), O_WRONLY));
  ASSERT_THAT(BackingPwrite(fd, "hello", 5, 0), IsOkAndHolds(5u));

  ASSERT_OK_AND_ASSIGN(std::vector<std::string> on_mount,
                       mount_watch.DrainText());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> on_backing,
                       backing_watch.DrainText());
  EXPECT_THAT(on_mount, ElementsAre("modify"));
  EXPECT_THAT(on_backing, ElementsAre("modify"));
}

// Reads every entry of the directory `path` (and drops them): a listing the
// mount has to answer, as a user's would be.
absl::Status ListDirectoryStatus(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_RDONLY | O_DIRECTORY));
  // chosen: one getdents64 call's worth of records.
  constexpr size_t kDirentBufBytes = size_t{32} * 1024;
  absl::FixedArray<char> entries(kDirentBufBytes);
  for (;;) {
    ASSIGN_OR_RETURN(ssize_t n,
                     BackingGetdents64(fd, entries.data(), entries.size()));
    if (n == 0) return absl::OkStatus();
  }
}

TEST(InotifyTest, ABackingChangeRaisesNoEventOnTheMount) {
  // fs/fuse has no fsnotify call, and the VFS raises events only in the
  // syscalls that make the change, which on the backing are the backing's
  // (dcfs(8) "Limitations", exclusive access to the backing tree).
  //
  // Independent of timing: change the backing, have the mount look at what
  // changed (a stat and a listing), make a marker change through the mount,
  // then read the mount's queue. It holds events in the order the syscalls
  // queued them, so one of the backing change would be ahead of the marker's.
  // The control, the backing's own watch, saw the changes.
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor created,
                         CreateSparse(Path(kMnt, "oob"), 0, 0));
  }
  ASSERT_OK_AND_ASSIGN(Notifier mount_watch, Notifier::Create());
  ASSERT_THAT(mount_watch.Watch(kMnt, kDirEvents), IsOk());
  ASSERT_THAT(mount_watch.Watch(Path(kMnt, "oob"), kDirEvents), IsOk());
  ASSERT_OK_AND_ASSIGN(Notifier backing_watch, Notifier::Create());
  ASSERT_THAT(backing_watch.Watch(Src(), kDirEvents), IsOk());
  ASSERT_THAT(backing_watch.Watch(Path(Src(), "oob"), kDirEvents), IsOk());

  std::string oob = Path(Src(), "oob");
  std::string created = Path(Src(), "oob_created");
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd, syscalls::open(oob, O_WRONLY));
    ASSERT_THAT(BackingWrite(fd, "x", 1), IsOkAndHolds(1u));
  }
  ASSERT_THAT(syscalls::chmod(oob, 0600), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd, CreateSparse(created, 0, 0));
  }
  ASSERT_THAT(syscalls::unlink(created), IsOk());

  ASSERT_THAT(syscalls::stat(Path(kMnt, "oob")), IsOk());
  ASSERT_THAT(ListDirectoryStatus(kMnt), IsOk());

  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor marker,
                         CreateSparse(Path(kMnt, "oob_marker"), 0, 0));
  }

  ASSERT_OK_AND_ASSIGN(std::vector<std::string> on_mount,
                       mount_watch.DrainText());
  EXPECT_THAT(on_mount, ElementsAre("create oob_marker"));
  // The control: the backing's watch saw the backing change (the file's own
  // watch on `oob` and the directory's both name it) and the marker, whose
  // creation passed through dcfs to the backing.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> backing,
                       backing_watch.DrainText());
  EXPECT_THAT(backing, Contains("modify oob"));
  EXPECT_THAT(backing, Contains("attrib oob"));
  EXPECT_THAT(backing, Contains("create oob_created"));
  EXPECT_THAT(backing, Contains("delete oob_created"));
  EXPECT_THAT(backing, Contains("create oob_marker"));
}

TEST(MappingAtimeThroughDcfsTest, OnlyTheMmapStampsTheBackingsAtime) {
  ExpectOnlyTheMmapStampsTheAtime(Path(kMnt, "mapped_atime"),
                                  Path(Src(), "mapped_atime"));
}

// fusectl, where the kernel keeps a directory per FUSE connection.
constexpr std::string_view kFusectl = "/sys/fs/fuse/connections";

absl::Status MountFusectl() {
  ASSIGN_OR_RETURN(std::string mountinfo, ReadMountinfo());
  if (absl::StrContains(mountinfo, absl::StrCat(" ", kFusectl, " "))) {
    return absl::OkStatus();
  }
  return BackingMount("fusectl", kFusectl, "fusectl", 0, nullptr);
}

// What the umount helper reads to learn that an unmount ended the superblock:
// the connection directory's name in fusectl leads nowhere once the last mount
// is gone. Removing a connection d_invalidate()s its dentry, so the name no
// longer resolves (simple_lookup makes a negative dentry): Linux v6.12
// fs/fuse/control.c:fuse_ctl_remove_conn, fs/dcache.c:d_invalidate,
// fs/libfs.c:simple_lookup; v6.18 through
// fs/libfs.c:simple_recursive_removal; v7.0
// through fs/libfs.c:simple_remove_by_name. Not
// st_nlink: v6.18 clears it (simple_recursive_removal), v6.12 never does.
TEST(FuseConnectionFactsTest, TheNameLeadsNowhereOnceTheLastMountIsGone) {
  ASSERT_THAT(MountFusectl(), IsOk());
  std::string mnt = Path(TestTmp(), "connection_mnt");
  std::string bind = Path(TestTmp(), "connection_bind");
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_THAT(Mkdir(bind), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                       StartDcfsMount({.source = Src(),
                                       .mountpoint = mnt,
                                       .cache_db = "/cache/connection.db"}));
  ASSERT_OK_AND_ASSIGN(std::string mountinfo, ReadMountinfo());
  std::optional<std::string> device = MountDeviceOfFuseDcfs(mountinfo, mnt);
  if (!device.has_value()) FAIL() << mountinfo;
  std::string name = Path(kFusectl, device->substr(device->find(':') + 1));
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       syscalls::open(name, O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct stat before, syscalls::stat(ProcFdPath(held)));
  ASSERT_THAT(BackingMount(mnt.c_str(), bind, nullptr, MS_BIND, nullptr),
              IsOk());

  ASSERT_THAT(BackingUmount2(mnt, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat after_first, syscalls::stat(name));
  EXPECT_EQ(after_first.st_ino, before.st_ino);
  EXPECT_EQ(after_first.st_dev, before.st_dev);

  ASSERT_THAT(BackingUmount2(bind, 0), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::stat(name).status()), ENOENT);
  // The directory held is still there to ask, as the helper does.
  EXPECT_THAT(syscalls::stat(ProcFdPath(held)), IsOk());
  EXPECT_THAT(daemon->Reap(), IsOk());

  // The device number is free again (the lowest free one is given), and a
  // connection made under it is a new directory under the same name: a
  // different inode number (fs/fuse/control.c:fuse_ctl_add_dentry, get_next_ino
  // at v6.12, the same in v6.18 and v7.0), so a name that leads to the same
  // inode number is the same directory.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount({.source = Src(),
                                       .mountpoint = mnt,
                                       .cache_db = "/cache/connection.db"}));
  ASSERT_OK_AND_ASSIGN(std::string mountinfo_again, ReadMountinfo());
  EXPECT_EQ(MountDeviceOfFuseDcfs(mountinfo_again, mnt), device);
  ASSERT_OK_AND_ASSIGN(struct stat renewed, syscalls::stat(name));
  EXPECT_NE(renewed.st_ino, before.st_ino);
  EXPECT_THAT(again->Unmount(), IsOk());
}

// Whether `held` and `named` are the same file.
bool SameFile(const struct stat &held, const struct stat &named) {
  return held.st_dev == named.st_dev && held.st_ino == named.st_ino;
}

// What the umount helper must not read as "the daemon's mount is gone": fusectl
// detached while the helper looked. The name of fusectl's root then leads to an
// empty mount point, not to the root held. Mounted again, fusectl is the same
// file system while the descriptor held keeps it alive (it has one superblock,
// shared by its mounts), so the name leads to the root held again.
//
// No proof: umount_wait (tools/parser_proof) was tried, and proves what the
// helper does with any answer. Its stand-in of stat(2) has no mounts: which
// file a name leads to after an unmount is the kernel's.
TEST(FuseConnectionFactsTest, ADetachedFusectlIsAnotherFileUntilItIsBack) {
  ASSERT_THAT(MountFusectl(), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor root,
                       syscalls::open(kFusectl, O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct stat held, syscalls::stat(ProcFdPath(root)));
  ASSERT_OK_AND_ASSIGN(struct stat before, syscalls::stat(kFusectl));
  ASSERT_TRUE(SameFile(held, before));
  // Lazily: the descriptor held keeps the mount busy.
  ASSERT_THAT(BackingUmount2(kFusectl, MNT_DETACH), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat detached, syscalls::stat(kFusectl));
  EXPECT_FALSE(SameFile(held, detached));
  ASSERT_THAT(BackingMount("fusectl", kFusectl, "fusectl", 0, nullptr), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat back, syscalls::stat(kFusectl));
  EXPECT_TRUE(SameFile(held, back));
}

// The value of the counter `name` ("request.REMOVEXATTR") in the cost
// counters `text`, one "name value" per line.
absl::StatusOr<uint64_t> CounterValue(std::string_view text,
                                      std::string_view name) {
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    std::pair<std::string_view, std::string_view> kv =
        absl::StrSplit(line, absl::MaxSplits(' ', 1));
    uint64_t value = 0;
    if (kv.first == name && absl::SimpleAtoi(kv.second, &value)) return value;
  }
  return NotFoundErrorBuilder() << "no counter " << name;
}

// A passthrough write through dcfs to a file that carries security.capability
// (fs/backing-file.c:backing_file_write_iter): the kernel sends dcfs a
// REMOVEXATTR of it, though the write itself never reaches dcfs. Counted by
// the daemon's cost counters, which each daemon writes to a file of its own
// in /tmp/cost-counters when it exits (guest_test.cc,
// EachDaemonWritesItsCostCountersToAFileOfItsOwn).
TEST(PassthroughCapabilityFactsTest, AWriteRemovesItThroughTheMount) {
  constexpr std::string_view kCounters = "/tmp/cost-counters";
  std::string source = Path(TestTmp(), "capwrite_src");
  std::string mnt = Path(TestTmp(), "capwrite_mnt");
  ASSERT_THAT(Mkdir(source), IsOk());
  ASSERT_THAT(Mkdir(mnt), IsOk());
  std::string backing_file = Path(source, "f");
  ASSERT_THAT(MakeFile(backing_file, 0, 0, 0644), IsOk());
  ASSERT_THAT(SetFileCapability(backing_file), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before,
                       ListDirectory(kCounters));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> daemon,
                       StartDcfsMount({.source = source,
                                       .mountpoint = mnt,
                                       .cache_db = "/cache/capwrite.db"}));
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         syscalls::open(Path(mnt, "f"), O_WRONLY));
    EXPECT_THAT(BackingPwrite(fd, "x\n", 2, 0), IsOkAndHolds(2));
  }
  ASSERT_THAT(daemon->Unmount(), IsOk());
  EXPECT_EQ(Capability(backing_file), "ENODATA");
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> after,
                       ListDirectory(kCounters));
  std::vector<std::string> added;
  for (const std::string &name : after) {
    if (!absl::c_linear_search(before, name)) added.push_back(name);
  }
  ASSERT_EQ(added.size(), 1u) << absl::StrJoin(added, " ");
  ASSERT_OK_AND_ASSIGN(std::string text,
                       ReadFileToString(Path(kCounters, added[0])));
  // The write went through passthrough: dcfs saw none.
  EXPECT_THAT(CounterValue(text, "request.WRITE"), IsOkAndHolds(0));
  EXPECT_THAT(CounterValue(text, "request.REMOVEXATTR"), IsOkAndHolds(1));
}

// The pages kswapd and direct reclaim scanned, from the text of /proc/vmstat.
// Both counters must be there: a kernel built without
// CONFIG_VM_EVENT_COUNTERS prints neither (Linux 6.12 and 6.18), and a sum
// over lines that are not there is 0, which is no proof that nothing was
// reclaimed. (testutil's reclaim-counters, bedrock's testutil.c, is the
// shell's.)
absl::StatusOr<uint64_t> PagesScannedIn(std::string_view vmstat) {
  constexpr std::string_view kKswapd = "pgscan_kswapd";
  constexpr std::string_view kDirect = "pgscan_direct";
  std::optional<uint64_t> kswapd;
  std::optional<uint64_t> direct;
  for (std::string_view line : absl::StrSplit(vmstat, '\n')) {
    std::vector<std::string_view> kv = absl::StrSplit(line, ' ');
    uint64_t n = 0;
    if (kv.size() != 2 || !absl::SimpleAtoi(kv[1], &n)) continue;
    if (kv[0] == kKswapd) kswapd = n;
    if (kv[0] == kDirect) direct = n;
  }
  if (kswapd.has_value() && direct.has_value()) return *kswapd + *direct;
  std::vector<std::string_view> missing;
  if (!kswapd.has_value()) missing.push_back(kKswapd);
  if (!direct.has_value()) missing.push_back(kDirect);
  return FailedPreconditionErrorBuilder()
         << "/proc/vmstat has no " << absl::StrJoin(missing, " and no ")
         << " line: the kernel is built without CONFIG_VM_EVENT_COUNTERS, or "
            "renamed the counter, and a sum of 0 would pass any amount of "
            "reclaim";
}

TEST(ReclaimCountersTest, BothCountersAreSummedAndEitherMissingIsAnError) {
  constexpr std::string_view kFull =
      "nr_free_pages 5\npgscan_kswapd 10\npgscan_direct 3\n"
      "pgscan_khugepaged 100\n";
  EXPECT_THAT(PagesScannedIn(kFull), IsOkAndHolds(13));
  EXPECT_THAT(PagesScannedIn("pgscan_kswapd 10\n"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("pgscan_direct")));
  EXPECT_THAT(PagesScannedIn("pgscan_direct 3\n"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("pgscan_kswapd")));
  EXPECT_THAT(PagesScannedIn("nr_free_pages 5\n"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("pgscan_kswapd and no pgscan_direct")));
}

// The mount, and the check that the guest never ran short of memory: the
// residency checks read the backing's page cache, which reclaim would empty
// (/proc/vmstat counts pages
// scanned by kswapd and by direct reclaim).
class FactsEnvironment : public ::testing::Environment {
 public:
  void SetUp() override { ASSERT_THAT(Prepare(), IsOk()); }

  // The mount's log (MountLog).
  absl::StatusOr<std::string> Log() const {
    if (mount_ == nullptr) {
      return FailedPreconditionErrorBuilder() << "No dcfs mount on " << kMnt;
    }
    return mount_->Log();
  }

  void TearDown() override {
    // SetUp may have failed before it mounted.
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t reclaim_after, PagesScanned());
    EXPECT_EQ(reclaim_after, reclaim_before_)
        << "the kernel reclaimed memory during the run: cached pages were "
           "evicted; raise this test's mem=";
  }

 private:
  absl::Status Prepare() {
    ASSIGN_OR_RETURN(reclaim_before_, PagesScanned());
    RETURN_IF_ERROR(Mkdir(Src()));
    RETURN_IF_ERROR(Mkdir(Native()));
    // stderrthreshold=0: the log says whether the kernel granted passthrough
    // (ExpectPassthroughGranted); vmodule=fuse_dispatch=2: it has a line for
    // every request (ExpectNoWriteReachedDcfs).
    ASSIGN_OR_RETURN(mount_,
                     StartDcfsMount({.source = Src(),
                                     .mountpoint = std::string(kMnt),
                                     .cache_db = "/cache/dcfs.db",
                                     .flags = {"stderrthreshold=0",
                                               "vmodule=fuse_dispatch=2"}}));
    return absl::OkStatus();
  }

  static absl::StatusOr<uint64_t> PagesScanned() {
    ASSIGN_OR_RETURN(std::string vmstat, ReadFileToString("/proc/vmstat"));
    return PagesScannedIn(vmstat);
  }

  absl_nullable std::unique_ptr<DaemonMount> mount_;
  uint64_t reclaim_before_ = 0;
};

FactsEnvironment *absl_nonnull const kEnvironment =
    static_cast<FactsEnvironment *>(
        ::testing::AddGlobalTestEnvironment(new FactsEnvironment));

absl::StatusOr<std::string> MountLog() { return kEnvironment->Log(); }

}  // namespace
}  // namespace dcfs
