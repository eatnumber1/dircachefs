// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A store through a MAP_SHARED mapping of a file dcfs serves without
// passthrough is data to a walk of the file's ranges. Without passthrough
// (the kernel refused it: here a backing that is an overlayfs over an
// overlayfs, stack depth 2, as stacked_backing_test.cc) the store dirties the
// FUSE inode's own page cache and reaches the backing only at writeback or at
// the unmap (fs/fuse/file.c: fuse_vma_close), so the backing still shows a
// hole there; dcfs answers lseek's SEEK_DATA and SEEK_HOLE of a file open for
// writing as the kernel does for a daemon with no lseek operation, from the
// size alone, so that a copy by data ranges (cp(1)) does not skip the store.

#include <fcntl.h>
#include <stdio.h>  // NOLINT(modernize-deprecated-headers): SEEK_END is its own
#include <sys/mman.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;

// chosen: a file of 1 MiB with one block of data at the start; the store is
// in the middle, on a page boundary, in the hole.
constexpr off_t kFileSize = 1 << 20;
constexpr size_t kBlock = 4096;
constexpr off_t kStoreAt = kFileSize / 2;

// Whether a walk of `path` by lseek(SEEK_DATA) and lseek(SEEK_HOLE) has
// `offset` inside a data range, or the errno that stopped it.
absl::StatusOr<bool> InADataRange(const std::string &path, off_t offset) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_CLOEXEC));
  off_t at = 0;
  for (;;) {
    absl::StatusOr<off_t> data = BackingLseek(fd, at, kSeekData);
    if (!data.ok()) {
      // ENXIO: no data at or after `at`, the end of the walk.
      if (StatusToErrno(data.status()) == ENXIO) return false;
      return data.status();
    }
    ASSIGN_OR_RETURN(off_t hole, BackingLseek(fd, *data, kSeekHole));
    if (*data <= offset && offset < hole) return true;
    at = hole;
  }
}

// A dcfs whose kernel has declined passthrough, over a sparse file.
struct Declined {
  // The file on the backing, and as dcfs serves it.
  std::string backing;
  std::string served;
  absl_nullable std::unique_ptr<DaemonMount> mount;
};

// `name` tells the tests' directories apart.
absl::StatusOr<Declined> MountDeclined(std::string_view name) {
  std::string root = absl::StrCat(TestTmp(), "/stack_", name);
  RETURN_IF_ERROR(Mkdir(root));
  RETURN_IF_ERROR(Mkdir(absl::StrCat(root, "/base")));
  ASSIGN_OR_RETURN(std::string one,
                   Overlay(root, "one", absl::StrCat(root, "/base")));
  ASSIGN_OR_RETURN(std::string top, Overlay(root, "two", one));
  std::string mnt = absl::StrCat(TestTmp(), "/mnt_", name);
  RETURN_IF_ERROR(Mkdir(mnt));
  Declined declined = {.backing = absl::StrCat(top, "/sparse"),
                       .served = absl::StrCat(mnt, "/sparse"),
                       .mount = nullptr};
  ASSIGN_OR_RETURN(FileDescriptor made,
                   BackingOpenat(DirFd::kCwd, declined.backing,
                                 O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644));
  RETURN_IF_ERROR(BackingFtruncate(made, kFileSize));
  std::string block(kBlock, 'x');
  RETURN_IF_ERROR(BackingPwrite(made, block.data(), block.size(), 0).status());
  RETURN_IF_ERROR(BackingFsync(made));
  ASSIGN_OR_RETURN(
      declined.mount,
      StartDcfsMount({.source = top,
                      .mountpoint = mnt,
                      .cache_db = absl::StrCat(TestTmp(), "/", name, ".db"),
                      .flags = {"stderrthreshold=0"}}));
  return declined;
}

TEST(SparseCopyDeclinedTest, AStoreThroughASharedMappingIsADataRange) {
  ASSERT_OK_AND_ASSIGN(Declined declined, MountDeclined("store"));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor writer,
      BackingOpenat(DirFd::kCwd, declined.served, O_RDWR | O_CLOEXEC));
  ASSERT_OK_AND_ASSIGN(
      void *map, syscalls::mmap(nullptr, kFileSize, PROT_READ | PROT_WRITE,
                                MAP_SHARED, writer, 0));
  // The store: in the page cache of the FUSE inode, not yet in the backing.
  SpanOf(static_cast<char *>(map), kFileSize)[kStoreAt] = 'y';

  ASSERT_OK_AND_ASSIGN(bool in_data, InADataRange(declined.served, kStoreAt));
  EXPECT_TRUE(in_data) << "offset " << kStoreAt
                       << " stored through a shared mapping is in a hole";
  ASSERT_OK_AND_ASSIGN(std::string log, declined.mount->Log());
  EXPECT_THAT(log, HasSubstr(kPassthroughOff))
      << "the test needs passthrough declined\n"
      << log;

  ASSERT_THAT(syscalls::munmap(map, kFileSize), IsOk());
  writer = FileDescriptor();
  EXPECT_THAT(declined.mount->Unmount(), IsOk());
}

// What a negative offset is, an error or the start, is the backing's to say:
// natively too it differs (LseekFactsTest).
TEST(SparseCopyDeclinedTest, ANegativeOffsetIsWhatTheBackingTakesItFor) {
  ASSERT_OK_AND_ASSIGN(Declined declined, MountDeclined("negative"));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor native,
      BackingOpenat(DirFd::kCwd, declined.backing, O_RDONLY | O_CLOEXEC));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor writer,
      BackingOpenat(DirFd::kCwd, declined.served, O_RDWR | O_CLOEXEC));
  auto seek = [](const FileDescriptor &fd, int whence) -> int64_t {
    absl::StatusOr<off_t> at = BackingLseek(fd, -1, whence);
    return at.ok() ? *at : -StatusToErrno(at.status());
  };
  // Where it is the start, the answers are those from there: dcfs says that a
  // file open for writing is all data. (btrfs, asked for data, tells what is on
  // the disk already from what is not; dcfs does not.)
  int64_t hole = seek(native, kSeekHole);
  EXPECT_EQ(seek(writer, kSeekHole), hole < 0 ? hole : kFileSize);
  EXPECT_EQ(seek(writer, kSeekData), hole < 0 ? seek(native, kSeekData) : 0);
  ASSERT_OK_AND_ASSIGN(std::string log, declined.mount->Log());
  EXPECT_THAT(log, HasSubstr(kPassthroughOff))
      << "the test needs passthrough declined\n"
      << log;
  writer = FileDescriptor();
  native = FileDescriptor();
  EXPECT_THAT(declined.mount->Unmount(), IsOk());
}

// A program may open a file to append and then clear the flag with fcntl(2)
// (F_SETFL), of which no request tells dcfs: what it writes, allocates and
// copies from then on goes where it says, as natively.
TEST(SparseCopyDeclinedTest, AnAppenderThatStopsAppendingWritesAndCopies) {
  ASSERT_OK_AND_ASSIGN(Declined declined, MountDeclined("appender"));
  std::string copy = "copy";
  std::string source = absl::StrCat(declined.served, ".source");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor from,
      BackingOpenat(DirFd::kCwd, source, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC,
                    0644));
  ASSERT_THAT(BackingPwrite(from, copy.data(), copy.size(), 0),
              IsOkAndHolds(copy.size()));
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       BackingOpenat(DirFd::kCwd, declined.served,
                                     O_WRONLY | O_APPEND | O_CLOEXEC));
  ASSERT_OK_AND_ASSIGN(int flags, syscalls::fcntl<F_GETFL>(writer));
  ASSERT_THAT(syscalls::fcntl<F_SETFL>(writer, flags & ~O_APPEND), IsOk());

  EXPECT_THAT(BackingPwrite(writer, "w", 1, 0), IsOkAndHolds(1));
  EXPECT_THAT(BackingFallocate(writer, 0, kFileSize, kBlock), IsOk());
  EXPECT_THAT(BackingCopyFileRange(from, 0, writer, kStoreAt, copy.size(), 0),
              IsOkAndHolds(copy.size()));
  EXPECT_THAT(BackingFsync(writer), IsOk());

  ASSERT_OK_AND_ASSIGN(
      FileDescriptor native,
      BackingOpenat(DirFd::kCwd, declined.backing, O_RDONLY | O_CLOEXEC));
  std::string start(2, '\0');
  EXPECT_THAT(BackingPread(native, start.data(), start.size(), 0),
              IsOkAndHolds(start.size()));
  EXPECT_EQ(start, "wx");
  std::string copied(copy.size(), '\0');
  EXPECT_THAT(BackingPread(native, copied.data(), copied.size(), kStoreAt),
              IsOkAndHolds(copied.size()));
  EXPECT_EQ(copied, copy);
  EXPECT_THAT(BackingLseek(native, 0, SEEK_END),
              IsOkAndHolds(kFileSize + static_cast<off_t>(kBlock)));
  ASSERT_OK_AND_ASSIGN(std::string log, declined.mount->Log());
  EXPECT_THAT(log, HasSubstr(kPassthroughOff))
      << "the test needs passthrough declined\n"
      << log;
  from = FileDescriptor();
  writer = FileDescriptor();
  native = FileDescriptor();
  EXPECT_THAT(declined.mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
