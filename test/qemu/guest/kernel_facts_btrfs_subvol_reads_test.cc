// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What asking a pinned btrfs subvolume root reads from the disk: the cases of
// kernel_facts_btrfs_subvol_test.cc that count reads after drop_caches, which
// leaves btrfs's metadata in memory before Linux 6.16 (btrfs 3649833a58b6),
// so they run on 6.18 and latest. Kernel citations are path:symbol in Linux
// v6.18.
#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/btrfs_tree.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_btrfs_subvol.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Not;

// What B7's two answers for a dead root cost on a live pinned one, in the
// cost cgroup's reads of vdb with the caches dropped: an fstat of the pin
// reads nothing. GET_SUBVOL_INFO searches the root tree for the back
// reference (fs/btrfs/ioctl.c:btrfs_ioctl_get_subvol_info): here that tree
// is its root node, kept in memory, so nothing is read; one of many
// subvolumes has leaves that can be. getdents of a root spanning leaves
// reads them (fs/btrfs/inode.c:btrfs_real_readdir), as the control does.
TEST_F(SubvolFactsTest, WhatAskingALivePinnedRootReads) {
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());
  // chosen: names enough for several 16 KiB leaves (each file is an inode
  // item, an inode ref, a dir item and a dir index).
  constexpr int kNames = 400;
  for (int i = 0; i < kNames; ++i) {
    ASSERT_THAT(WriteFile(InSrc(absl::StrCat("sv/file-", i))), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor pin,
                       BackingOpenat(root_, "sv", O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       BackingOpenat(root_, "sv", O_RDONLY | O_DIRECTORY));
  // The read requests `fn` costs after the caches are dropped.
  auto reads = [&](auto fn) -> absl::StatusOr<uint64_t> {
    RETURN_IF_ERROR(DropCachesQuiesced(Src()));
    ASSIGN_OR_RETURN(uint64_t before, CostCgroupReadRequests("vdb"));
    RETURN_IF_ERROR(fn());
    ASSIGN_OR_RETURN(uint64_t after, CostCgroupReadRequests("vdb"));
    return after - before;
  };
  EXPECT_THAT(reads([&] { return BackingFstat(pin).status(); }),
              IsOkAndHolds(0u));
  EXPECT_THAT(reads([&] { return InfoOf(dir).status(); }), IsOkAndHolds(0u));
  // chosen: one getdents64 call's worth, enough to reach a leaf.
  constexpr size_t kRecordBytes = 32768;
  std::vector<char> buf(kRecordBytes);
  EXPECT_THAT(reads([&] {
                return BackingGetdents64(dir, buf.data(), buf.size()).status();
              }),
              IsOkAndHolds(Not(0u)));
  EXPECT_THAT(
      reads([&] {
        return StatAt(root_, absl::StrCat("sv/file-", kNames - 1)).status();
      }),
      IsOkAndHolds(Not(0u)))
      << "the counter is blind";
}

// What a decode of a pinned root's handle costs, with a root tree of many
// subvolumes and the caches dropped: fs/btrfs/export.c:btrfs_get_dentry
// takes the root from memory (fs/btrfs/disk-io.c:btrfs_get_root_ref,
// btrfs_lookup_fs_root, before any read) and the pinned inode from the
// inode cache (btrfs_iget), so it reads nothing, while GET_SUBVOL_INFO,
// the control, reads the root tree's leaves. Once the subvolume is deleted
// the decode is ESTALE with the pin still held: btrfs_get_root_ref refuses
// a root of no references (check_ref) before it reaches the inode.
TEST_F(SubvolFactsTest, DecodingAPinnedRootsHandleReadsNothingAndSeesItsEnd) {
  // chosen: enough subvolumes that the root tree, which holds a root item
  // and two references for each, has leaves below its root node.
  constexpr int kSubvolumes = 200;
  for (int i = 0; i < kSubvolumes; ++i) {
    ASSERT_THAT(subvolumes_.Create(Src(), absl::StrCat("many-", i)), IsOk());
  }
  ASSERT_THAT(subvolumes_.Create(Src(), "sv"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor pin,
                       BackingOpenat(root_, "sv", O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       BackingOpenat(root_, "sv", O_RDONLY | O_DIRECTORY));
  // The handle name_to_handle_at gives, with its generation, as
  // PinBoundary keeps it for CheckPinLive.
  ASSERT_OK_AND_ASSIGN(Handle handle, HandleOf(root_, "sv"));
  // The read requests `fn` costs after the caches are dropped.
  auto reads = [&](auto fn) -> absl::StatusOr<uint64_t> {
    RETURN_IF_ERROR(DropCachesQuiesced(Src()));
    ASSIGN_OR_RETURN(uint64_t before, CostCgroupReadRequests("vdb"));
    RETURN_IF_ERROR(fn());
    ASSIGN_OR_RETURN(uint64_t after, CostCgroupReadRequests("vdb"));
    return after - before;
  };
  EXPECT_THAT(
      reads([&] {
        return BackingOpenByHandleAt(root_, handle.get(), O_PATH).status();
      }),
      IsOkAndHolds(0u));
  EXPECT_THAT(reads([&] { return InfoOf(dir).status(); }),
              IsOkAndHolds(Not(0u)))
      << "the counter is blind, or the root tree has no leaves";

  ASSERT_THAT(subvolumes_.Delete(Src(), "sv"), IsOk());
  EXPECT_EQ(OpenErrno(root_, handle), ESTALE);
  ASSERT_OK_AND_ASSIGN(struct stat of_pin, BackingFstat(pin));
  EXPECT_EQ(of_pin.st_ino, BTRFS_FIRST_FREE_OBJECTID) << "still pinned";
}

}  // namespace
}  // namespace dcfs
