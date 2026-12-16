// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// DESTROY with a file open (DirCacheFS::Destroy). A SIGTERM ends
// the daemon's loop while a reader still holds a file open: the kernel sends
// no RELEASE, so DESTROY finds the file in the daemon's open files, takes its
// last look at it (a held fill through the descriptor the daemon holds) and
// the shutdown is still recorded clean. A close just before an unmount cannot
// make this happen on every run (its RELEASE may or may not be read before the
// connection is aborted: fs/fuse/file.c fuse_file_put, fs/fuse/inode.c
// fuse_conn_destroy, Linux v6.12 and v6.18), so the open stays open here.
#include <fcntl.h>
#include <sys/wait.h>

#include <csignal>
#include <memory>
#include <string>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;

TEST(DestroyWithOpenFileTest, TheShutdownIsCleanAndRecordedClean) {
  std::string src = absl::StrCat(TestTmp(), "/destroy_open_src");
  std::string mnt = "/mnt";
  std::string cache = "/cache/destroy_open.db";
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(WriteStringToFile(absl::StrCat(src, "/f"), "content"), IsOk());
  MountSpec spec = {.source = src, .mountpoint = mnt, .cache_db = cache};

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> daemon,
                       DcfsMount::Start(spec));
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  // The OPEN has been replied to when open returns: the daemon holds the file.
  ASSERT_OK_AND_ASSIGN(FileDescriptor reader,
                       syscalls::open(absl::StrCat(mnt, "/f"), O_RDONLY));
  ASSERT_THAT(syscalls::kill(pid, SIGTERM), IsOk());
  // The daemon leaves the mount, dead, as it does on any SIGTERM.
  ASSERT_OK_AND_ASSIGN(int wait_status, daemon->Reap());
  EXPECT_TRUE(WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == 0)
      << "wait status " << wait_status;
  // The dead mount answers the close with ENOTCONN, which is its own answer.
  EXPECT_THAT(reader.Close(), StatusIs(absl::StatusCode::kFailedPrecondition));
  ASSERT_THAT(RunCommand({"/bin/umount", mnt}), IsOk());

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> again,
                       DcfsMount::Start(spec));
  ASSERT_OK_AND_ASSIGN(std::string log, again->Log());
  EXPECT_FALSE(absl::StrContains(log, "did not shut down cleanly")) << log;
  EXPECT_THAT(again->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
