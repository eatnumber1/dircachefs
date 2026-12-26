// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No descriptor of a symbolic link, FIFO, socket or device node reaches the
// filesystem's fsync (docs/plan/notes/fsync-without-spinups-2026-12-23.md,
// "Which objects cannot be fsynced"). Not a fact of one filesystem: the VFS
// decides it before any filesystem is asked, so it runs once, on the guest's
// ext4. An O_PATH descriptor is refused by fsync with EBADF (fs/sync.c:
// do_fsync, fdget); a symbolic link and a socket cannot be opened (ELOOP,
// ENXIO: fs/namei.c:do_open); a FIFO's and a device's descriptor goes to the
// pipe's or the driver's file operations, which have no fsync (EINVAL). What
// each filesystem keeps of them over a power cut is
// kernel_facts_special_fsync_test's. Citations are Linux v6.18.

#include <fcntl.h>

#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/special_objects.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;

// "ok", or the errno's name.
std::string Result(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

// The tries, as "O_PATH: fsync EBADF; open: ENXIO; reopen through /proc:
// ENXIO". An open that works is followed by its fsync.
std::string Tries(const std::string &path) {
  absl::StatusOr<FileDescriptor> by_path =
      BackingOpenat(DirFd::kCwd, path, O_PATH | O_NOFOLLOW);
  if (!by_path.ok()) return Result(by_path.status());
  std::string tries =
      absl::StrCat("O_PATH: fsync ", Result(BackingFsync(*by_path)));
  absl::StatusOr<FileDescriptor> opened =
      BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
  absl::StrAppend(
      &tries, "; open: ",
      opened.ok() ? absl::StrCat("ok, fsync ", Result(BackingFsync(*opened)))
                  : Result(opened.status()));
  absl::StatusOr<FileDescriptor> reopened =
      BackingOpenat(DirFd::kCwd, ProcFdPath(*by_path), O_RDONLY | O_NONBLOCK);
  absl::StrAppend(&tries, "; reopen through /proc: ",
                  reopened.ok() ? absl::StrCat("ok, fsync ",
                                               Result(BackingFsync(*reopened)))
                                : Result(reopened.status()));
  return tries;
}

TEST(SpecialObjectsFsyncTest, NoDescriptorOfTheseReachesTheirInodesFsync) {
  std::vector<std::string> found;
  for (const Special &special : Specials()) {
    std::string path = absl::StrCat(TestTmp(), "/special_", special.name);
    ASSERT_THAT(special.make(path), IsOk());
    found.push_back(absl::StrCat(special.name, ": ", Tries(path)));
  }
  EXPECT_THAT(
      found,
      ElementsAre("symlink: O_PATH: fsync EBADF; open: ELOOP; reopen through "
                  "/proc: ELOOP",
                  "fifo: O_PATH: fsync EBADF; open: ok, fsync EINVAL; reopen "
                  "through /proc: ok, fsync EINVAL",
                  "socket: O_PATH: fsync EBADF; open: ENXIO; reopen through "
                  "/proc: ENXIO",
                  "device node: O_PATH: fsync EBADF; open: ok, fsync EINVAL; "
                  "reopen through /proc: ok, fsync EINVAL"));
}

}  // namespace
}  // namespace dcfs
