// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A sparse file through dcfs has the holes it has on the backing filesystem
// (russ, 2026-12-11: "Behave like the backing"): dcfs forwards lseek's
// SEEK_DATA and SEEK_HOLE to the backing descriptor. Without that the kernel's
// FUSE client answers them from the file's size alone (fs/fuse/file.c:
// fuse_lseek falls back to generic_file_llseek when the daemon has no lseek
// operation), as if the file had no holes, and a program that copies a file by
// its data ranges (cp(1), xfstests generic/251's copies of an fsstress tree)
// reads every hole as data and writes it out: the copy is allocated in full
// and the disk fills. Each case is made natively on the test's disk (vdb, at
// TestTmp()) and through dcfs, mounted on /mnt over a directory of it, and the
// two answers must be the same.

#include <fcntl.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr std::string_view kMnt = "/mnt";
// chosen: a multiple of every block size the three file systems use (64 KiB
// pages on some kernels), and the data's size: one block of each end.
constexpr off_t kBlock = 1 << 16;
// chosen: large enough that a copy's allocation is far from a few blocks,
// small enough for the guest's disk and the test's time.
constexpr off_t kFileSize = 32 << 20;
// A copy that keeps the holes is allocated within this of the two data blocks
// (an extent tree or a btrfs inline extent adds some, never megabytes).
constexpr off_t kAllocationSlack = 1 << 20;

// stat(2): st_blocks counts 512-byte units, whatever the file system's block.
constexpr int64_t kStatBlockBytes = 512;

class SparseCopyTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string name =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    source_ = Path(TestTmp(), name);
    ASSERT_THAT(Mkdir(source_), IsOk());
    // Two data blocks, at the start and at the end, with a hole between.
    ASSERT_THAT(MakeSparse(Path(source_, "sparse")), IsOk());
    ASSERT_OK_AND_ASSIGN(
        mount_,
        DcfsMount::Start({.source = source_,
                          .mountpoint = std::string(kMnt),
                          .cache_db = absl::StrCat("/tmp/", name, ".db"),
                          .flags = {}}));
  }

  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  static absl::Status MakeSparse(const std::string &path) {
    ASSIGN_OR_RETURN(
        FileDescriptor fd,
        backing::BackingOpenat(DirFd::Cwd(), path,
                               O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644));
    RETURN_IF_ERROR(backing::BackingFtruncate(fd, kFileSize));
    std::string block(kBlock, 'x');
    RETURN_IF_ERROR(
        backing::BackingPwrite(fd, block.data(), block.size(), 0).status());
    RETURN_IF_ERROR(backing::BackingPwrite(fd, block.data(), block.size(),
                                           kFileSize - kBlock)
                        .status());
    return absl::OkStatus();
  }

  static absl::StatusOr<FileDescriptor> OpenFile(const std::string &path) {
    return backing::BackingOpenat(DirFd::Cwd(), path, O_RDONLY | O_CLOEXEC);
  }

  // The data ranges of the file at `path` as lseek(SEEK_DATA/SEEK_HOLE)
  // walks them (what cp(1) does), as "start-end" text; or the errno.
  static std::string Ranges(const std::string &path) {
    absl::StatusOr<FileDescriptor> fd = OpenFile(path);
    if (!fd.ok()) return Outcome(absl::StatusOr<int>(fd.status()));
    std::string out;
    off_t at = 0;
    for (;;) {
      absl::StatusOr<off_t> data =
          backing::BackingLseek(*fd, at, backing::kSeekData);
      if (!data.ok()) {
        // ENXIO: no data at or after `at`, the end of the walk.
        if (StatusToErrno(data.status()) == ENXIO) return out;
        return absl::StrCat(out, Outcome(data));
      }
      absl::StatusOr<off_t> hole =
          backing::BackingLseek(*fd, *data, backing::kSeekHole);
      if (!hole.ok()) return absl::StrCat(out, Outcome(hole));
      absl::StrAppend(&out, *data, "-", *hole, " ");
      at = *hole;
    }
  }

  // `from` copied to `to` by its data ranges, as cp(1) copies a file whose
  // lseek finds holes: only the ranges are read and written, the size is set
  // first. The bytes allocated to the copy, by its st_blocks, after the
  // filesystem has written it out (delayed allocation counts in st_blocks, but
  // a sync leaves nothing to doubt); or the errno.
  static absl::StatusOr<int64_t> CopyByRanges(const std::string &from,
                                              const std::string &to) {
    ASSIGN_OR_RETURN(FileDescriptor in, OpenFile(from));
    ASSIGN_OR_RETURN(
        FileDescriptor out,
        backing::BackingOpenat(DirFd::Cwd(), to,
                               O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644));
    ASSIGN_OR_RETURN(struct stat st, backing::BackingFstat(in));
    RETURN_IF_ERROR(backing::BackingFtruncate(out, st.st_size));
    off_t at = 0;
    std::vector<char> buffer(kBlock);
    for (;;) {
      absl::StatusOr<off_t> data =
          backing::BackingLseek(in, at, backing::kSeekData);
      if (!data.ok()) {
        if (StatusToErrno(data.status()) == ENXIO) break;
        return data.status();
      }
      ASSIGN_OR_RETURN(off_t hole,
                       backing::BackingLseek(in, *data, backing::kSeekHole));
      for (off_t pos = *data; pos < hole;) {
        ASSIGN_OR_RETURN(
            size_t got,
            backing::BackingPread(
                in, buffer.data(),
                static_cast<size_t>(std::min<off_t>(kBlock, hole - pos)), pos));
        if (got == 0) break;
        ASSIGN_OR_RETURN(size_t put,
                         backing::BackingPwrite(out, buffer.data(), got, pos));
        pos += static_cast<off_t>(put);
      }
      at = hole;
    }
    RETURN_IF_ERROR(backing::BackingFsync(out));
    ASSIGN_OR_RETURN(struct stat copied, backing::BackingFstat(out));
    return static_cast<int64_t>(copied.st_blocks) * kStatBlockBytes;
  }

  std::string source_;
  std::unique_ptr<DcfsMount> mount_;
};

// lseek(SEEK_DATA) and lseek(SEEK_HOLE) walk the same ranges through dcfs as
// on the backing: the two data blocks, not the whole file.
TEST_F(SparseCopyTest, TheDataRangesAreTheBackings) {
  std::string native = Ranges(Path(source_, "sparse"));
  EXPECT_THAT(native, ::testing::Not(::testing::HasSubstr("-1 ")));
  ExpectSameAsBacking(native, Ranges(Path(kMnt, "sparse")));
}

// A copy by data ranges made through dcfs is as sparse as one made natively:
// the bytes allocated to it (st_blocks) are the two data blocks and no more.
TEST_F(SparseCopyTest, ACopyByRangesKeepsTheHoles) {
  ASSERT_OK_AND_ASSIGN(
      int64_t native,
      CopyByRanges(Path(source_, "sparse"), Path(source_, "copy_native")));
  ASSERT_OK_AND_ASSIGN(int64_t served, CopyByRanges(Path(kMnt, "sparse"),
                                                    Path(kMnt, "copy_served")));
  EXPECT_LT(native, (2 * kBlock) + kAllocationSlack) << "the native copy";
  EXPECT_LT(served, (2 * kBlock) + kAllocationSlack)
      << "the copy through dcfs allocated " << served << " bytes of a file of "
      << kFileSize << " with two data blocks; natively " << native;
}

// A block written through dcfs into the middle hole is data to a walk of the
// ranges as it is natively: the walk through the mount and the walk of the
// backing agree, and show three ranges, the written block between the two
// that were there (the open here is a passthrough one: the write goes to the
// backing at once).
TEST_F(SparseCopyTest, ABlockWrittenThroughTheMountIsADataRange) {
  // chosen: the middle of the file, a multiple of kBlock.
  constexpr off_t kMiddle = kFileSize / 2;
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        backing::BackingOpenat(DirFd::Cwd(), Path(kMnt, "sparse"),
                               O_RDWR | O_CLOEXEC));
    std::string block(kBlock, 'y');
    ASSERT_OK_AND_ASSIGN(
        size_t put,
        backing::BackingPwrite(fd, block.data(), block.size(), kMiddle));
    ASSERT_EQ(put, block.size());
    ASSERT_THAT(backing::BackingFsync(fd), IsOk());
  }
  std::string native = Ranges(Path(source_, "sparse"));
  ExpectSameAsBacking(native, Ranges(Path(kMnt, "sparse")));
  EXPECT_EQ(absl::c_count(native, ' '), 3) << "the ranges natively: " << native;
}

}  // namespace
}  // namespace dcfs
