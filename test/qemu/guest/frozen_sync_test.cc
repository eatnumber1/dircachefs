// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// While SOURCE's filesystem is frozen (fsfreeze, an LVM snapshot), a sync
// answers and the cache serves: a call that waits for the thaw, as every change
// does (fs/super.c:sb_start_write, Linux v6.18), would keep dcfs's one thread
// and with it every request, those the cache answers too. The syncs' own calls,
// a syncfs or an fsync with nothing left to write, do not wait. A failure is a
// guest that hangs until its limit. And the point's rows go: no crash after it
// makes a start read their objects again.

#include <fcntl.h>
#include <linux/fs.h>  // FIFREEZE, FITHAW
#include <linux/magic.h>
#include <sys/statfs.h>

#include <memory>
#include <string>
#include <string_view>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep (FIFREEZE's)
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dcfs_ioctl_request.h"  // IWYU pragma: keep
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;

constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kTestutil = "/test/data/testutil";
// Whether an ext4 here has a journal, as its disk is made (BUILD.bazel).
#ifdef DCFS_NO_JOURNAL
constexpr bool kJournal = false;
#else
constexpr bool kJournal = true;
#endif

TEST(FrozenSyncTest, ASyncAnswersAndTheCacheServesAndTheRowsGo) {
  std::string source = absl::StrCat(TestTmp(), "/src");
  ASSERT_THAT(Mkdir(source), IsOk());
  // The cache is not on the filesystem that is frozen.
  std::string cache = "/tmp/cache";
  ASSERT_THAT(Mkdir(cache), IsOk());
  MountSpec spec = {.source = source,
                    .mountpoint = std::string(kMnt),
                    .cache_db = cache + "/dcfs.db"};
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount(spec));
  std::string dir = absl::StrCat(kMnt, "/d");
  ASSERT_THAT(Mkdir(dir), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(dir, "/in")), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor backing,
      BackingOpenat(DirFd::kCwd, source, O_RDONLY | O_DIRECTORY));
  {
    ASSERT_THAT(BackingIoctl<FIFREEZE>(backing, 0), IsOk());
    absl::Cleanup thaw = [&backing] {
      EXPECT_THAT(BackingIoctl<FITHAW>(backing, 0), IsOk());
    };
    // A periodic point, which has the mutations' rows to sync.
    EXPECT_THAT(RunCommand({std::string(kTestutil), "sync-point",
                            std::string(kMnt), "--", "ls", dir}),
                IsOk());
    EXPECT_THAT(syscalls::statfs(kMnt), IsOk());
    ASSERT_THAT(mount->Alive(), IsOk());
    // The three rows (the root, d and in) go while it is frozen, but on an ext4
    // with a journal, where the change that proves the commit has to wait for
    // the thaw.
    ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(TestTmp()));
    bool proved_later = kJournal && fs.f_type == EXT4_SUPER_MAGIC;
    std::string rows = absl::StrCat(TestTmp(), "-rows");
    ASSERT_THAT(
        RunCommand({"/bin/sh", "-c",
                    absl::StrCat(kTestutil, " sql ", spec.cache_db,
                                 " 'SELECT count(*) FROM dirty' >", rows)}),
        IsOk());
    EXPECT_THAT(ReadFileToString(rows),
                IsOkAndHolds(proved_later ? "3\n" : "0\n"));
  }
  // The point did its work: its rows went with it, or on ext4 go with the next
  // change (a step after each request), whose own two are left for the start
  // after a crash. The kernel's settings are back: no other point comes.
  ASSERT_THAT(Mkdir(absl::StrCat(kMnt, "/proof")), IsOk());
  constexpr int kSteps = 16;
  for (int i = 0; i < kSteps; ++i) {
    ASSERT_THAT(syscalls::statfs(kMnt), IsOk());
  }
  ASSERT_THAT(mount->Crash(), IsOk());
  ASSERT_OK_AND_ASSIGN(mount, StartDcfsMount(spec));
  EXPECT_THAT(mount->Log(), IsOkAndHolds(HasSubstr("recovered 2 dirty")));

  // A program's own sync, which has those two: apart, since on xfs and btrfs it
  // clears them itself.
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor root,
        BackingOpenat(DirFd::kCwd, std::string(kMnt), O_RDONLY | O_DIRECTORY));
    ASSERT_THAT(BackingIoctl<FIFREEZE>(backing, 0), IsOk());
    absl::Cleanup thaw = [&backing] {
      EXPECT_THAT(BackingIoctl<FITHAW>(backing, 0), IsOk());
    };
    EXPECT_THAT(BackingIoctl<kDcfsIocSync>(root), IsOk());
    ASSERT_THAT(mount->Alive(), IsOk());
  }
  backing = FileDescriptor();
  ASSERT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
