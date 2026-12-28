// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether echo 3 > /proc/sys/vm/drop_caches evicts btrfs metadata, pinned: a
// read of metadata after the drop reaches the disk only where it does. Linux
// v6.16-rc1 fixed it (3649833a58b6 "btrfs: fix broken drop_caches on extent
// buffer folios"): before it, the extent buffer folios of the btree inode
// kept a reference that made mm/truncate.c:mapping_evict_folio skip them
// (fs/btrfs/extent_io.c:attach_extent_buffer_folio, Linux v6.12), so the
// metadata stayed in memory and the read cost no request. Measured: on 6.12.122
// a getdents64 of a directory of many files after the drop counted no read
// request on the disk, on 6.18.68 it did.
//
// The tests that read the cost cgroup's io.stat after a drop and expect a
// metadata read to count (kernel_facts_btrfs_subvol_reads_test) need the fact:
// they name the need drop_caches_evicts_btrfs_metadata, which the kernels
// that have the fix provide
// (@bedrock//third_party/linux/qemu/provides_6_18.txt).
//
// The kernel is told apart by its release (uname(2)), as
// kernel_facts_test.cc does for ext4's emergency_ro; the test passes on each
// kernel by expecting what that kernel does.

#include <fcntl.h>
#include <sys/utsname.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// Whether a kernel of release `release` (uname's) is Linux 6.16 or later,
// where 3649833a58b6 (v6.16-rc1) is.
bool EvictsBtrfsMetadata(std::string_view release) {
  constexpr int kMajor = 6;
  constexpr int kMinor = 16;
  std::vector<std::string_view> parts =
      absl::StrSplit(release, absl::ByAnyChar(".-"));
  int major = 0;
  int minor = 0;
  return parts.size() >= 2 && absl::SimpleAtoi(parts[0], &major) &&
         absl::SimpleAtoi(parts[1], &minor) &&
         (major > kMajor || (major == kMajor && minor >= kMinor));
}

TEST(BtrfsDropCachesFacts, TheDropEvictsMetadataOnlyWithTheFix) {
  std::string dir = absl::StrCat(TestTmp(), "/many");
  ASSERT_THAT(Mkdir(dir), IsOk());
  // chosen: names enough for several 16 KiB leaves (each file is an inode
  // item, an inode ref, a dir item and a dir index), so that a listing
  // reads below the root node.
  constexpr int kNames = 400;
  for (int i = 0; i < kNames; ++i) {
    ASSERT_THAT(WriteFile(absl::StrCat(dir, "/file-", i)), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());

  ASSERT_THAT(DropCachesQuiesced(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
  // chosen: one getdents64 call's worth, enough to reach a leaf.
  constexpr size_t kRecordBytes = 32768;
  std::vector<char> buf(kRecordBytes);
  ASSERT_THAT(BackingGetdents64(fd, buf.data(), buf.size()), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t after, CostCgroupReadRequests("vdb"));

  if (EvictsBtrfsMetadata(uts.release)) {
    EXPECT_GT(after, before) << uts.release << ": the drop evicts metadata";
  } else {
    EXPECT_EQ(after, before) << uts.release << ": the drop leaves metadata";
  }
}

}  // namespace
}  // namespace dcfs
