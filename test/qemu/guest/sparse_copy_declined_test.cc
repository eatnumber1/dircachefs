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
#include <sys/mman.h>

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;

// chosen: a file of 1 MiB with one block of data at the start; the store is
// in the middle, on a page boundary, in the hole.
constexpr off_t kFileSize = 1 << 20;
constexpr size_t kBlock = 4096;
constexpr off_t kStoreAt = kFileSize / 2;

// Whether a walk of `path` by lseek(SEEK_DATA) and lseek(SEEK_HOLE) has
// `offset` inside a data range, or the errno that stopped it.
absl::StatusOr<bool> InADataRange(const std::string &path, off_t offset) {
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      backing::BackingOpenat(DirFd::Cwd(), path, O_RDONLY | O_CLOEXEC));
  off_t at = 0;
  for (;;) {
    absl::StatusOr<off_t> data =
        backing::BackingLseek(fd, at, backing::kSeekData);
    if (!data.ok()) {
      // ENXIO: no data at or after `at`, the end of the walk.
      if (StatusToErrno(data.status()) == ENXIO) return false;
      return data.status();
    }
    ASSIGN_OR_RETURN(off_t hole,
                     backing::BackingLseek(fd, *data, backing::kSeekHole));
    if (*data <= offset && offset < hole) return true;
    at = hole;
  }
}

TEST(SparseCopyDeclinedTest, AStoreThroughASharedMappingIsADataRange) {
  std::string root = absl::StrCat(TestTmp(), "/stack_declined");
  ASSERT_THAT(Mkdir(root), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(root, "/base")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string one,
                       Overlay(root, "one", absl::StrCat(root, "/base")));
  ASSERT_OK_AND_ASSIGN(std::string top, Overlay(root, "two", one));
  std::string mnt = absl::StrCat(TestTmp(), "/mnt_declined");
  ASSERT_THAT(Mkdir(mnt), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor made,
        backing::BackingOpenat(DirFd::Cwd(), absl::StrCat(top, "/sparse"),
                               O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644));
    ASSERT_THAT(backing::BackingFtruncate(made, kFileSize), IsOk());
    std::string block(kBlock, 'x');
    ASSERT_THAT(
        backing::BackingPwrite(made, block.data(), block.size(), 0).status(),
        IsOk());
    ASSERT_THAT(backing::BackingFsync(made), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> mount,
      DcfsMount::Start({.source = top,
                        .mountpoint = mnt,
                        .cache_db = absl::StrCat(TestTmp(), "/declined.db"),
                        .flags = {"stderrthreshold=0"}}));

  std::string served = absl::StrCat(mnt, "/sparse");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor writer,
      backing::BackingOpenat(DirFd::Cwd(), served, O_RDWR | O_CLOEXEC));
  ASSERT_OK_AND_ASSIGN(
      void *map, syscalls::mmap(nullptr, kFileSize, PROT_READ | PROT_WRITE,
                                MAP_SHARED, writer, 0));
  // The store: in the page cache of the FUSE inode, not yet in the backing.
  static_cast<char *>(map)[kStoreAt] = 'y';

  ASSERT_OK_AND_ASSIGN(bool in_data, InADataRange(served, kStoreAt));
  EXPECT_TRUE(in_data) << "offset " << kStoreAt
                       << " stored through a shared mapping is in a hole";
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  EXPECT_THAT(log, HasSubstr(kPassthroughOff))
      << "the test needs passthrough declined\n"
      << log;

  ASSERT_THAT(syscalls::munmap(map, kFileSize), IsOk());
  writer = FileDescriptor();
  EXPECT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
