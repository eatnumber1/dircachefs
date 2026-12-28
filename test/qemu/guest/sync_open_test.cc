// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a power cut leaves of a copy_file_range(2) and an fallocate(2) on a file
// opened with O_SYNC or O_DSYNC, natively and through dcfs (row F3087). A write
// on such an open is the kernel's (per_open_flags_test.cc); after these two
// FUSE sends no FSYNC (fs/fuse/file.c:__fuse_copy_file_range,
// fuse_file_fallocate, Linux v6.18), so dcfs syncs. The native column is the
// kernel's own answer on each filesystem (Linux v6.12 and v6.18):
// - a copy within ext4 is a splice, whose write is synced like any
//   (fs/splice.c:iter_file_splice_write, include/linux/fs.h:iocb_flags); within
//   xfs and btrfs a clone, which either file's flag syncs
//   (fs/xfs/xfs_file.c:xfs_file_remap_range, fs/btrfs/reflink.c:
//   btrfs_remap_file_range);
// - an allocation is synced by ext4 and xfs (fs/ext4/extents.c:ext4_fallocate,
//   fs/xfs/xfs_file.c:xfs_file_fallocate), and not by btrfs, where dcfs does
//   more than natively.
// The cut is dm-flakey's drop_writes right after the call, and the daemon is
// killed. Each case has a cut of its own: a sync of one file commits what the
// journal has of the others.

#include <fcntl.h>

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/fsync_facts.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;

constexpr std::string_view kMnt = "/mnt";
// Two blocks: a clone takes whole ones.
constexpr size_t kLength = 8192;

struct Case {
  bool copies = true;  // Else it allocates.
  int source_flags = 0;
  int flags = 0;
  // Whether it is on the disk after the cut.
  bool natively = false;
  bool through_dcfs = false;
};

std::vector<Case> Cases(std::string_view fs) {
  std::vector<Case> cases = {
      {},
      {.flags = O_DSYNC, .natively = true, .through_dcfs = true},
      {.flags = O_SYNC, .natively = true, .through_dcfs = true},
      {.source_flags = O_SYNC, .natively = fs != "ext4", .through_dcfs = true},
      {.copies = false},
  };
  for (int flags : {O_DSYNC, O_SYNC}) {
    cases.push_back({.copies = false,
                     .flags = flags,
                     .natively = fs != "btrfs",
                     .through_dcfs = true});
  }
  return cases;
}

class SyncOpenTest : public FailingDiskTest {
 protected:
  // Makes the call of `c` on an old, empty file, natively or `through` dcfs,
  // cuts the power, and says whether the disk has what it did.
  absl::StatusOr<bool> IsKept(std::string_view fs, const Case &c, bool through);

 private:
  static absl::Status Call(const Case &c, std::string_view dir,
                           std::string_view name);
  // How many calls there were: each has files and a cache of its own.
  int calls_ = 0;
};

absl::Status SyncOpenTest::Call(const Case &c, std::string_view dir,
                                std::string_view name) {
  ASSIGN_OR_RETURN(FileDescriptor to,
                   BackingOpenat(DirFd::kCwd, absl::StrCat(dir, "/", name),
                                 O_WRONLY | c.flags));
  if (!c.copies) return BackingFallocate(to, 0, 0, kLength);
  ASSIGN_OR_RETURN(
      FileDescriptor from,
      BackingOpenat(DirFd::kCwd, absl::StrCat(dir, "/", name, ".from"),
                    O_RDONLY | c.source_flags));
  ASSIGN_OR_RETURN(size_t copied,
                   BackingCopyFileRange(from, 0, to, 0, kLength, 0));
  if (copied != kLength) return InternalErrorBuilder() << "a short copy";
  return absl::OkStatus();
}

absl::StatusOr<bool> SyncOpenTest::IsKept(std::string_view fs, const Case &c,
                                          bool through) {
  // No commit of the filesystem's own meanwhile.
  std::string_view options = fs == "ext4" ? "commit=2147483" : MountOptions(fs);
  std::string name = absl::StrCat("f", ++calls_);
  std::string copied(kLength, 'c');
  RETURN_IF_ERROR(Mount(fs, options));
  {
    RETURN_IF_ERROR(WriteFile(absl::StrCat(mount_point_, "/", name)));
    RETURN_IF_ERROR(
        WriteFile(absl::StrCat(mount_point_, "/", name, ".from"), copied));
    ASSIGN_OR_RETURN(
        FileDescriptor root,
        BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY | O_DIRECTORY));
    RETURN_IF_ERROR(BackingSyncfs(root));
  }
  if (through) {
    ASSIGN_OR_RETURN(std::unique_ptr<DaemonMount> absl_nonnull mount,
                     StartDcfsMount({.source = mount_point_,
                                     .mountpoint = std::string(kMnt),
                                     .cache_db = absl::StrCat(TestTmp(), "/",
                                                              name, ".db")}));
    RETURN_IF_ERROR(Call(c, kMnt, name));
    RETURN_IF_ERROR(DropWrites());
    RETURN_IF_ERROR(mount->Crash());
  } else {
    RETURN_IF_ERROR(Call(c, mount_point_, name));
    RETURN_IF_ERROR(DropWrites());
  }
  RETURN_IF_ERROR(Unmount());
  RETURN_IF_ERROR(Works());
  RETURN_IF_ERROR(Mount(fs, options));
  ASSIGN_OR_RETURN(std::string found,
                   ReadFileToString(absl::StrCat(mount_point_, "/", name)));
  RETURN_IF_ERROR(Unmount());
  if (found.empty()) return false;
  if (found == (c.copies ? copied : std::string(kLength, '\0'))) return true;
  return InternalErrorBuilder() << "neither the old file nor the new one, but "
                                << found.size() << " bytes of something else";
}

TEST_F(SyncOpenTest, ACopyOrAnAllocationOnItOutlivesAPowerCut) {
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  ASSERT_OK_AND_ASSIGN(std::string fs, VariantFilesystem());
  for (const Case &c : Cases(fs)) {
    SCOPED_TRACE(absl::StrCat(c.copies ? "copy_file_range" : "fallocate",
                              ", source flags ", c.source_flags, ", flags ",
                              c.flags));
    EXPECT_THAT(IsKept(fs, c, /*through=*/false), IsOkAndHolds(c.natively))
        << "natively";
    EXPECT_THAT(IsKept(fs, c, /*through=*/true), IsOkAndHolds(c.through_dcfs))
        << "through dcfs";
  }
}

}  // namespace
}  // namespace dcfs
