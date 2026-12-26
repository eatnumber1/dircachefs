// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A change that returns an error can have changed the inode all the same. dcfs
// has the kernel forget the attributes of what a change that failed names
// (DirCacheFS::MutationReturned), since the error does not say which it was.
// The disk is full, and the caller an ordinary user, who gets none of root's
// reserve: no fault is made.

#include <fcntl.h>
#include <sys/statfs.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/acl_naming.h"
#include "test/qemu/guest/coarse_clock.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

constexpr mode_t kModeBits = 07777;
constexpr mode_t kOwnerOnly = 0600;
constexpr mode_t kDirMode = 0755;

// The disk of TestTmp() with no block free but root's reserve, until this goes.
class FullDisk {
 public:
  FullDisk() = default;
  FullDisk(const FullDisk &) = delete;
  FullDisk &operator=(const FullDisk &) = delete;
  FullDisk(FullDisk &&) = delete;
  FullDisk &operator=(FullDisk &&) = delete;
  ~FullDisk() { EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, path_, 0), IsOk()); }

  absl::Status Fill() const {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     syscalls::open(path_, O_CREAT | O_WRONLY, kOwnerOnly));
    ASSIGN_OR_RETURN(struct statfs disk, BackingFstatfs(fd));
    return BackingFallocate(
        fd, 0, 0,
        static_cast<off_t>(disk.f_bavail *
                           static_cast<uint64_t>(disk.f_bsize)));
  }

 private:
  std::string path_ = absl::StrCat(TestTmp(), "/fill");
};

std::string Outcome(const absl::Status &status) {
  return status.ok() ? "ok" : ErrnoToErrorName(StatusToErrno(status));
}

absl::StatusOr<std::string> AsAlice(
    absl::FunctionRef<absl::StatusOr<std::string>()> fn) {
  Identity alice = {.uid = kAliceUid, .gid = kAliceGid, .groups = {kAliceGid}};
  return InChild(fn, alice);
}

absl::Status MakeAlicesFile(const std::string &path) {
  RETURN_IF_ERROR(WriteFile(path, "data"));
  return BackingFchownat(DirFd::kCwd, path, kAliceUid, kAliceGid, 0);
}

// ext4_setattr puts the mode into the inode, then changes the ACL
// (posix_acl_chmod), and returns the error of that (fs/ext4/inode.c, Linux
// v6.18; btrfs and xfs too). The ACL here is too long for the inode, and lies
// in one block for both files that have it (fs/ext4/xattr.c:
// ext4_xattr_block_set), so that a change of one's takes a new block.
TEST(KernelFactsFailedChangesTest, AChmodThatFailsCanHaveChangedTheMode) {
  constexpr size_t kEntries = 64;  // chosen: 516 bytes, of a block's 4096
  std::string file = absl::StrCat(TestTmp(), "/changed");
  for (const std::string &path : {file, absl::StrCat(TestTmp(), "/other")}) {
    ASSERT_THAT(MakeAlicesFile(path), IsOk());
    ASSERT_THAT(BackingSetxattr(path, "system.posix_acl_access",
                                AclNaming(kBobUid, kEntries), 0),
                IsOk());
  }
  FullDisk full;
  ASSERT_THAT(full.Fill(), IsOk());
  auto mode = [&]() -> absl::StatusOr<std::string> {
    ASSIGN_OR_RETURN(struct stat st, syscalls::stat(file));
    return absl::StrFormat("%o", st.st_mode & kModeBits);
  };
  EXPECT_THAT(mode(), IsOkAndHolds("660"));
  EXPECT_THAT(AsAlice([&]() -> absl::StatusOr<std::string> {
                return Outcome(syscalls::chmod(file, kOwnerOnly));
              }),
              IsOkAndHolds("ENOSPC"));
  EXPECT_THAT(mode(), IsOkAndHolds("600"));
}

// __ext4_link stamps the file's ctime, then adds the name, for which the full
// directory needs a block, and takes back the link count alone
// (fs/ext4/namei.c, Linux v6.18).
TEST(KernelFactsFailedChangesTest, ALinkThatFailsCanHaveChangedTheCtime) {
  std::string file = absl::StrCat(TestTmp(), "/linked");
  std::string links = absl::StrCat(TestTmp(), "/links");
  ASSERT_THAT(MakeAlicesFile(file), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, links, kDirMode), IsOk());
  ASSERT_THAT(BackingFchownat(DirFd::kCwd, links, kAliceUid, kAliceGid, 0),
              IsOk());
  FullDisk full;
  ASSERT_THAT(full.Fill(), IsOk());
  auto link_when_full = [&]() -> absl::StatusOr<std::string> {
    // The directory's block of 4096 bytes holds 19 of these names.
    constexpr int kLinks = 100;
    constexpr size_t kLongName = 200;
    auto link = [&](int i) {
      std::string name =
          absl::StrCat(links, "/", i, std::string(kLongName, 'n'));
      return BackingLinkat(DirFd::kCwd, file, DirFd::kCwd, name, 0);
    };
    int i = 0;
    while (i < kLinks && link(i).ok()) ++i;
    ASSIGN_OR_RETURN(struct stat before, syscalls::stat(file));
    RETURN_IF_ERROR(WaitOutEveryStamp());
    std::string outcome = Outcome(link(i));
    ASSIGN_OR_RETURN(struct stat after, syscalls::stat(file));
    bool later = std::pair(after.st_ctim.tv_sec, after.st_ctim.tv_nsec) >
                 std::pair(before.st_ctim.tv_sec, before.st_ctim.tv_nsec);
    return absl::StrCat(outcome, later ? ", ctime later" : ", ctime same");
  };
  EXPECT_THAT(AsAlice(link_when_full), IsOkAndHolds("ENOSPC, ctime later"));
}

}  // namespace
}  // namespace dcfs
