// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A request of dcfs's never removes or moves a name the host has a mount on
// (formal/ident.tla, HostMountsKept). dcfs reads SOURCE through a private
// clone of its mount, which shows the directory a mount covers, but makes
// its calls from the host's mount namespace, where the kernel refuses to
// remove or rename a name with a mount on it (fs/namei.c:vfs_rmdir,
// vfs_rename and vfs_unlink, is_local_mountpoint, Linux v6.18;
// kernel_facts_clone_test.cc, C6). From the clone's namespace the same call
// would succeed and detach the host's mount
// (formal/known_bugs/ident_requests_in_private_ns).

#include <fcntl.h>
#include <linux/stat.h>

#include <cerrno>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// guest/init made /mnt.
constexpr std::string_view kMnt = "/mnt";

// The mount id of `path` (statx(2), STATX_MNT_ID), or 0 on an error, which
// the caller's comparison then reports.
uint64_t MountIdOf(const std::string &path) {
  absl::StatusOr<struct statx> stx = backing::BackingStatx(
      DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW, STATX_MNT_ID);
  EXPECT_THAT(stx, IsOk()) << path;
  return stx.ok() ? stx->stx_mnt_id : 0;
}

// The errno a failed call gave, or 0 for a success.
int ErrnoOf(const absl::Status &status) {
  return status.ok() ? 0 : StatusToErrno(status);
}

// "seen" is looked up through dcfs before the host mounts on it, "unseen"
// only after; "bound" is a file the host bind-mounts another file on. Each
// removal and rename through dcfs fails with EBUSY, and the host's mounts
// stay where they were.
TEST(HostMountsKeptTest, ANameTheHostMountsOnIsNeitherRemovedNorMoved) {
  std::string src = absl::StrCat(TestTmp(), "/src");
  ASSERT_THAT(Mkdir(src), IsOk());
  for (std::string_view dir : {"seen", "unseen"}) {
    ASSERT_THAT(Mkdir(absl::StrCat(src, "/", dir)), IsOk());
  }
  ASSERT_THAT(WriteFile(absl::StrCat(src, "/bound")), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(src, "/other")), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> mount,
      DcfsMount::Start({.source = src,
                        .mountpoint = std::string(kMnt),
                        .cache_db = absl::StrCat(TestTmp(), "/dcfs.db")}));
  ASSERT_THAT(
      backing::BackingFstatat(DirFd::Cwd(), absl::StrCat(kMnt, "/seen")),
      IsOk());

  std::vector<std::string> host_mounts;
  absl::Cleanup unmount = [&host_mounts] {
    for (const std::string &path : host_mounts) {
      EXPECT_THAT(backing::BackingUmount2(path, 0), IsOk()) << path;
    }
  };
  for (std::string_view dir : {"seen", "unseen"}) {
    std::string path = absl::StrCat(src, "/", dir);
    ASSERT_THAT(backing::BackingMount("tmpfs", path, "tmpfs", 0, nullptr),
                IsOk());
    host_mounts.push_back(path);
  }
  std::string bound = absl::StrCat(src, "/bound");
  ASSERT_THAT(backing::BackingMount(absl::StrCat(src, "/other").c_str(), bound,
                                    nullptr, MS_BIND, nullptr),
              IsOk());
  host_mounts.push_back(bound);
  uint64_t source_mount = MountIdOf(src);

  for (std::string_view dir : {"seen", "unseen"}) {
    std::string served = absl::StrCat(kMnt, "/", dir);
    EXPECT_EQ(
        ErrnoOf(backing::BackingUnlinkat(DirFd::Cwd(), served, AT_REMOVEDIR)),
        EBUSY)
        << "rmdir " << served;
    EXPECT_EQ(
        ErrnoOf(backing::BackingRenameat2(DirFd::Cwd(), served, DirFd::Cwd(),
                                          absl::StrCat(served, ".moved"), 0)),
        EBUSY)
        << "rename " << served;
  }
  EXPECT_EQ(ErrnoOf(backing::BackingUnlinkat(DirFd::Cwd(),
                                             absl::StrCat(kMnt, "/bound"), 0)),
            EBUSY)
      << "unlink " << kMnt << "/bound";

  for (const std::string &path : host_mounts) {
    EXPECT_NE(MountIdOf(path), source_mount)
        << path << " is no longer a mount of the host's";
  }
  std::move(unmount).Invoke();
  EXPECT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
