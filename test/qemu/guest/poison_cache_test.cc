// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A failed fsync of the cache database's WAL poisons the cache.
// The request it failed in gets EIO; the daemon renames the database and its
// -wal to *.poisoned, over an older set, and ends with exit
// status 32 (kMountExitFailure), a failed Status returned out of main(); the
// next start makes a fresh database. The daemon is //dcfs:main_static_hold
// (dcfs/testonly/hold_hooks.cc), whose fsync of a -wal file under
// $DCFS_HOLD_CACHE_PREFIX fails with EIO while $DCFS_HOLD_DIR/fail_wal_fsync
// exists.

#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/wait.h>

#include <cerrno>
#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/exit_status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

// include-cleaner looks for setenv in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the function's header
#include <stdlib.h>

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AnyOf;
using ::testing::HasSubstr;
using ::testing::StartsWith;

constexpr std::string_view kHoldDir = "/tmp/hold";
// The cache database's directory: hold_hooks.cc fails the fsyncs of the
// -wal files under it.
constexpr std::string_view kCacheDir = "/cache";
// guest/init made /mnt.
constexpr std::string_view kMnt = "/mnt";
// The cache database's files.
constexpr std::string_view kSuffixes[] = {"", "-wal"};
// The file that SQLite would keep the WAL's index in, and dcfs has none of.
constexpr std::string_view kIndex = "-shm";

std::string CacheFile(std::string_view suffix, std::string_view poisoned = "") {
  return absl::StrCat(kCacheDir, "/poison.db", suffix, poisoned);
}

bool Exists(const std::string &path) {
  return BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW).ok();
}

TEST(PoisonCacheTest, AFailedWalFsyncEndsTheDaemonAndTheNextStartIsFresh) {
  ASSERT_THAT(Mkdir(kHoldDir), IsOk());
  // The daemon inherits these.
  // NOLINTBEGIN(concurrency-mt-unsafe): the test has no other thread
  ASSERT_EQ(::setenv("DCFS_HOLD_DIR", std::string(kHoldDir).c_str(), 1), 0);
  ASSERT_EQ(
      ::setenv("DCFS_HOLD_CACHE_PREFIX", std::string(kCacheDir).c_str(), 1), 0);
  // NOLINTEND(concurrency-mt-unsafe)
  // An older poisoned set, which the new one replaces.
  for (std::string_view suffix : kSuffixes) {
    ASSERT_THAT(WriteFile(CacheFile(suffix, ".poisoned"), "old"), IsOk());
  }
  ASSERT_THAT(WriteFile(CacheFile(kIndex, ".poisoned"), "old"), IsOk());
  std::string src = absl::StrCat(TestTmp(), "/src");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(src, "/f"), "x"), IsOk());
  // The daemon is given a symlink to the database: it renames the file that
  // the link leads to, not the link.
  std::string link = absl::StrCat(kCacheDir, "/link.db");
  ASSERT_THAT(BackingSymlinkat("poison.db", DirFd::kCwd, link), IsOk());
  // No periodic durable point (the quiet kernel's periodic writeback is
  // off, and dcfs's with it, pinned for a noisy guest too): the FSYNC's is
  // the WAL's first fsync after the open's commits.
  // INFO lines in the log: the next start's recovery line.
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  MountSpec spec = {.source = src,
                    .mountpoint = std::string(kMnt),
                    .cache_db = link,
                    .flags = {"stderrthreshold=0"}};
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount(spec));
  // The lookup and the open commit to the cache, so the FSYNC's durable
  // point fsyncs the WAL.
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held,
      BackingOpenat(DirFd::kCwd, absl::StrCat(kMnt, "/f"), O_RDONLY));
  ASSERT_THAT(WriteFile(absl::StrCat(kHoldDir, "/fail_wal_fsync")), IsOk());

  absl::Status synced = BackingFsync(held);

  EXPECT_EQ(StatusToErrno(synced), EIO) << synced;
  // The daemon serves nothing after that request: the next FSYNC (always a
  // request) is failed by the connection's end, ECONNABORTED if it was
  // queued before the daemon aborted the connection, ENOTCONN if after
  // (fs/fuse/dev.c: fuse_abort_conn ends the pending ones with
  // -ECONNABORTED; fuse_get_req refuses a new one with -ENOTCONN, Linux
  // v7.3-rc7). A daemon that served on would answer it (EIO, the failure it
  // holds); checked before the wait, so that such a daemon fails the test
  // rather than hang it in Reap.
  absl::Status again_synced = BackingFsync(held);
  ASSERT_THAT(StatusToErrno(again_synced), AnyOf(ECONNABORTED, ENOTCONN))
      << again_synced;
  ASSERT_OK_AND_ASSIGN(int wait_status, mount->Reap());
  std::string log = mount->Log().value_or("");
  ASSERT_TRUE(WIFEXITED(wait_status)) << wait_status << log;
  EXPECT_EQ(WEXITSTATUS(wait_status), kMountExitFailure) << log;
  EXPECT_THAT(log, HasSubstr(CacheFile("", ".poisoned")));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd,
                              absl::StrCat(kHoldDir, "/fail_wal_fsync"), 0),
              IsOk());
  for (std::string_view suffix : kSuffixes) {
    EXPECT_FALSE(Exists(CacheFile(suffix))) << suffix;
    absl::StatusOr<std::string> aside =
        ReadFileToString(CacheFile(suffix, ".poisoned"));
    ASSERT_THAT(aside, IsOk()) << suffix;
    EXPECT_NE(*aside, "old") << suffix;
  }
  EXPECT_FALSE(Exists(CacheFile(kIndex)));
  EXPECT_FALSE(Exists(CacheFile(kIndex, ".poisoned")));
  // SQLite's header (https://sqlite.org/fileformat2.html, "The Database
  // Header").
  EXPECT_THAT(ReadFileToString(CacheFile("", ".poisoned")),
              IsOkAndHolds(StartsWith("SQLite format 3")));
  // The dead mount, left for umount; the held file keeps it busy.
  ASSERT_THAT(BackingUmount2(kMnt, MNT_DETACH), IsOk());

  // The next start: a fresh database, as at the first mount (a fresh
  // cache_state row records a clean shutdown), serving the backing's tree.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount(spec));
  EXPECT_THAT(CompareTrees(kMnt, src), IsOk());
  std::string again_log = again->Log().value_or("");
  EXPECT_THAT(again_log, HasSubstr("recovery: the last run ended cleanly"));
  EXPECT_THAT(again->Unmount(), IsOk()) << again->Log().value_or("");
}

}  // namespace
}  // namespace dcfs
