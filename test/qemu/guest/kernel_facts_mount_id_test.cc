// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the unique mount id (statx's STATX_MNT_ID_UNIQUE) is, which dcfs's
// start compares with the last run's to know whether it serves the same
// instance of the backing filesystem (russ, 2026-12-22, "Ok to your option
// 2 recommendation"; dcfs/backing.cc:StartRun):
// - it is a per-boot 64-bit counter, taken anew for every struct mount and
//   never given back (fs/namespace.c:mnt_alloc_id: atomic64_inc_return of
//   mnt_id_ctr at Linux v6.12, ++mnt_id_ctr under mnt_id_xa's lock at v6.18
//   and v7.3-rc7; mnt_free_id frees only the 32-bit id), so an unmount and
//   a mount of the same device give an id no earlier mount of the boot had;
// - statx of a descriptor reports the mount the descriptor was opened
//   through (fs/stat.c:vfs_statx_path: real_mount(path->mnt)->
//   mnt_id_unique, at all three tags), for the descriptor's whole life;
// - a mount never changes its superblock (mnt.mnt_sb is set once, by
//   fs/namespace.c:vfs_create_mount and clone_mnt at v6.12, by setup_mnt
//   at v6.18 and v7.3-rc7, and assigned nowhere else), so the same id
//   means the same instance; a remount (MS_REMOUNT) keeps the mount and so
//   the id; a bind mount of the same filesystem is another mount, with
//   another id (the start then recovers: the safe side);
// - reading it makes no request to the disk;
// and of the id mapping of the mount, which a start compares too
// (dcfs/backing.cc:ForgetOwnersMappedOtherwise): an attached mount keeps it,
// and statmount(2) shows it since Linux 6.15.
// STATX_MNT_ID_UNIQUE is from 98d2b4308197 (v6.8-rc1); the oldest kernel
// tested is 6.12.
//
// vdc is the filesystem each test mounts and unmounts; vdb holds TestTmp().

#include <fcntl.h>
#include <linux/mount.h>
#include <linux/stat.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_release.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Eq;
using ::testing::Ne;

// The unique mount id of the mount `fd` was opened through.
absl::StatusOr<uint64_t> MountId(const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(fd, "", AT_EMPTY_PATH, STATX_MNT_ID_UNIQUE));
  if ((stx.stx_mask & STATX_MNT_ID_UNIQUE) == 0) {
    return absl::InternalError("statx gave no STATX_MNT_ID_UNIQUE");
  }
  return stx.stx_mnt_id;
}

// The kinds of request counted: read, write and flush.
constexpr size_t kRequestKinds = 3;

// vdc's read, write and flush requests so far (/sys/block/vdc/stat:
// Documentation/block/stat.rst's fields 1, 5 and 16, counted from 1).
absl::StatusOr<std::array<uint64_t, kRequestKinds>> Requests() {
  constexpr std::array<size_t, kRequestKinds> kColumns = {0, 4, 15};
  ASSIGN_OR_RETURN(std::string text, ReadFileToString("/sys/block/vdc/stat"));
  std::vector<std::string_view> fields =
      absl::StrSplit(text, absl::ByAnyChar(" \n"), absl::SkipEmpty());
  std::array<uint64_t, kRequestKinds> requests{};
  for (size_t i = 0; i < kColumns.size(); ++i) {
    if (fields.size() <= kColumns[i] ||
        !absl::SimpleAtoi(fields[kColumns[i]], &requests[i])) {
      return absl::InternalError(absl::StrCat("vdc's stat: ", text));
    }
  }
  return requests;
}

class MountIdFactsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(mount_point_, syscalls::mkdtemp(absl::StrCat(
                                           TestTmp(), "/mnt_XXXXXX")));
  }

  // vdc mounted at the mount point, and its root open. Quiet, as
  // sync_point_cost_test.cc mounts it, so that ext4 issues no request of
  // its own inside ReadingTheIdMakesNoRequest's window: no thread zeroing
  // inode tables (noinit_itable), no prefetch of block bitmaps at the mount
  // (no_prefetch_block_bitmaps), no journal commit on a timer within a test
  // (commit=3600), no discard.
  absl::StatusOr<FileDescriptor> Mount() {
    RETURN_IF_ERROR(BackingMount(
        "/dev/vdc", mount_point_, "ext4", 0,
        "commit=3600,noinit_itable,no_prefetch_block_bitmaps,nodiscard"));
    return BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY);
  }

  std::string mount_point_;
};

// Each unmount and mount of the same device at the same path: an id no
// earlier mount of the boot had, larger than the last.
TEST_F(MountIdFactsTest, EachMountOfTheDeviceHasANewLargerId) {
  constexpr int kCycles = 4;
  std::vector<uint64_t> ids;
  for (int i = 0; i < kCycles; ++i) {
    ASSERT_OK_AND_ASSIGN(FileDescriptor root, Mount());
    ASSERT_OK_AND_ASSIGN(uint64_t id, MountId(root));
    ids.push_back(id);
    root = FileDescriptor();
    ASSERT_THAT(BackingUmount2(mount_point_, 0), IsOk());
  }
  for (size_t i = 1; i < ids.size(); ++i) {
    EXPECT_GT(ids[i], ids[i - 1]) << "cycle " << i;
  }
  // They count up from 2^31 (fs/namespace.c:mnt_alloc_id), so a boot's stay
  // far below the 2^63 of a signed integer.
  constexpr uint64_t kFirst = uint64_t{1} << 31;
  EXPECT_GE(ids.front(), kFirst);
  EXPECT_LT(ids.back(), 2 * kFirst);
}

// An open descriptor keeps its mount's id: a remount keeps the mount, and
// a later mount of the same filesystem elsewhere (a bind mount) is another.
TEST_F(MountIdFactsTest, ARemountKeepsTheIdAndABindMountHasAnother) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, Mount());
  ASSERT_OK_AND_ASSIGN(uint64_t id, MountId(root));
  ASSERT_THAT(BackingMount(nullptr, mount_point_, nullptr,
                           MS_REMOUNT | MS_NOATIME, nullptr),
              IsOk());
  EXPECT_THAT(MountId(root), IsOkAndHolds(id));
  ASSERT_OK_AND_ASSIGN(std::string bind, syscalls::mkdtemp(absl::StrCat(
                                             TestTmp(), "/bind_XXXXXX")));
  ASSERT_THAT(
      BackingMount(mount_point_.c_str(), bind, nullptr, MS_BIND, nullptr),
      IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor bound,
      BackingOpenat(DirFd::kCwd, bind, O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(MountId(bound), IsOkAndHolds(Ne(id)));
  EXPECT_THAT(MountId(root), IsOkAndHolds(id));
  bound = FileDescriptor();
  EXPECT_THAT(BackingUmount2(bind, 0), IsOk());
  root = FileDescriptor();
  EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
}

// A mount gets its id mapping before it is attached, and never another one,
// whether it has one or not (fs/namespace.c:can_idmap_mount).
TEST_F(MountIdFactsTest, AnAttachedMountsIdMappingCannotChange) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, Mount());
  ASSERT_OK_AND_ASSIGN(FileDescriptor userns, UserNamespaceMappingRootTo(1000));
  ASSERT_OK_AND_ASSIGN(FileDescriptor other, UserNamespaceMappingRootTo(2000));
  EXPECT_EQ(StatusToErrno(IdmapDetachedMount(root, userns)), EINVAL);
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor clone,
      syscalls::open_tree(DirFd::kCwd, mount_point_, OPEN_TREE_CLONE));
  root = FileDescriptor();
  EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
  ASSERT_THAT(IdmapDetachedMount(clone, userns), IsOk());
  ASSERT_THAT(syscalls::move_mount(clone, "", DirFd::kCwd, mount_point_,
                                   MOVE_MOUNT_F_EMPTY_PATH),
              IsOk());
  EXPECT_EQ(StatusToErrno(IdmapDetachedMount(clone, other)), EPERM);
  clone = FileDescriptor();
  EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
}

// The maps in the order they were given, as the caller's user namespace has
// their ids; of a mount that is not idmapped nothing, on every kernel.
TEST_F(MountIdFactsTest, TheKernelShowsAMountsMapsSince615) {
  ASSERT_OK_AND_ASSIGN(bool shows_maps, KernelIsAtLeast(6, 15));
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, Mount());
  ASSERT_OK_AND_ASSIGN(uint64_t plain, MountId(root));
  EXPECT_THAT(syscalls::statmount_id_maps(plain),
              IsOkAndHolds(Eq(std::nullopt)));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor clone,
      syscalls::open_tree(DirFd::kCwd, mount_point_, OPEN_TREE_CLONE));
  root = FileDescriptor();
  EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::statmount_id_maps(plain).status()), ENOENT);
  // As many lines as a map can have, 340 (UID_GID_MAP_MAX_EXTENTS), each short:
  // the write that sets a map is of less than a page.
  constexpr int kMostLines = 340;
  constexpr int kShownFrom = 1000;
  std::string map;
  std::vector<std::string> shown;
  for (int i = 0; i < kMostLines; ++i) {
    // No two lines are next to each other, so the kernel keeps them apart.
    int id = 2 * i;
    shown.push_back(absl::StrCat(id, " ", kShownFrom + id, " 1"));
    absl::StrAppend(&map, shown.back(), "\n");
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor userns, UserNamespaceWithMap(map));
  ASSERT_THAT(IdmapDetachedMount(clone, userns), IsOk());
  ASSERT_THAT(syscalls::move_mount(clone, "", DirFd::kCwd, mount_point_,
                                   MOVE_MOUNT_F_EMPTY_PATH),
              IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t mapped, MountId(clone));
  std::string lines = absl::StrJoin(shown, ",");
  std::optional<std::string> want;
  if (shows_maps) want = absl::StrCat("uid ", lines, ";gid ", lines);
  EXPECT_THAT(syscalls::statmount_id_maps(mapped), IsOkAndHolds(want));
  clone = FileDescriptor();
  EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
}

// Reading the id of an open descriptor reaches no disk: vdc's read, write
// and flush counts stay as they were.
TEST_F(MountIdFactsTest, ReadingTheIdMakesNoRequest) {
  constexpr int kReads = 16;
  ASSERT_OK_AND_ASSIGN(FileDescriptor root, Mount());
  ASSERT_THAT(MountId(root), IsOk());
  ASSERT_OK_AND_ASSIGN(auto before, Requests());
  for (int i = 0; i < kReads; ++i) ASSERT_THAT(MountId(root), IsOk());
  ASSERT_OK_AND_ASSIGN(auto after, Requests());
  EXPECT_EQ(after, before);
  root = FileDescriptor();
  EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
}

}  // namespace
}  // namespace dcfs
