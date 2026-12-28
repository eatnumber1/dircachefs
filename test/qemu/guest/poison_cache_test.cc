// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A failed fsync of the cache database's WAL poisons the cache (russ,
// 2026-12-28: "Just do an orderly emergency shutdown (leave a dangling mount so
// no writes go to the backing) and leave it for the administrator to fix.").
// The request it failed in gets EIO; the daemon leaves the dead mount and the
// database's files as they are, and ends with exit status 32
// (kMountExitFailure), a failed Status returned out of main(). Until a reboot
// no start takes that database, nor a new one in its place while the dead mount
// lives. The daemon is //dcfs:main_static_hold (dcfs/testonly/hold_hooks.cc),
// whose fsync of a -wal file under $DCFS_HOLD_CACHE_PREFIX fails with EIO while
// $DCFS_HOLD_DIR/fail_wal_fsync exists.

#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/wait.h>

#include <cerrno>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/exit_status.h"
#include "dcfs/fsck.h"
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
using ::absl_testing::StatusIs;
using ::testing::_;
using ::testing::AnyOf;
using ::testing::HasSubstr;

constexpr std::string_view kHoldDir = "/tmp/hold";
// The cache database's directory: hold_hooks.cc fails the fsyncs of the
// -wal files under it.
constexpr std::string_view kCacheDir = "/cache";
// guest/init made /mnt.
constexpr std::string_view kMnt = "/mnt";
// The cache database's files.
constexpr std::string_view kSuffixes[] = {"", "-wal"};

std::string CacheFile(std::string_view suffix) {
  return absl::StrCat(kCacheDir, "/poison.db", suffix);
}

std::string FailFile() { return absl::StrCat(kHoldDir, "/fail_wal_fsync"); }

class PoisonCacheTest : public ::testing::Test {
 protected:
  void SetUp() override {
    if (absl::Status made = Mkdir(kHoldDir); StatusToErrno(made) != EEXIST) {
      ASSERT_THAT(made, IsOk());
    }
    // The daemon inherits these.
    // NOLINTBEGIN(concurrency-mt-unsafe): the test has no other thread
    ASSERT_EQ(::setenv("DCFS_HOLD_DIR", std::string(kHoldDir).c_str(), 1), 0);
    ASSERT_EQ(
        ::setenv("DCFS_HOLD_CACHE_PREFIX", std::string(kCacheDir).c_str(), 1),
        0);
    // NOLINTEND(concurrency-mt-unsafe)
    std::string src = absl::StrCat(
        TestTmp(), "/",
        ::testing::UnitTest::GetInstance()->current_test_info()->name());
    ASSERT_THAT(Mkdir(src), IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(src, "/f"), "x"), IsOk());
    // The daemon is given a symlink to the database: what it remembers is the
    // file that the link leads to.
    std::string link = absl::StrCat(kCacheDir, "/link.db");
    ASSERT_THAT(BackingSymlinkat("poison.db", DirFd::kCwd, link), IsOk());
    // INFO lines in the log: a start's recovery line.
    spec_ = {.source = src,
             .mountpoint = std::string(kMnt),
             .cache_db = link,
             .flags = {"stderrthreshold=0"}};
  }
  void TearDown() override {
    for (std::string_view suffix : {"", "-wal", "-recorded"}) {
      Remove(CacheFile(suffix));
    }
    Remove(spec_.cache_db);
  }

  static void Remove(const std::string &path) {
    absl::Status removed = BackingUnlinkat(DirFd::kCwd, path, 0);
    if (StatusToErrno(removed) != ENOENT) EXPECT_THAT(removed, IsOk());
  }

  // Serves until the FSYNC of a file, left open in `held_`, meets a failed
  // fsync of the WAL, and the daemon has ended of it.
  void FailTheCachesDisk() {
    // No periodic durable point (the quiet kernel's periodic writeback is
    // off, and dcfs's with it, pinned for a noisy guest too): the FSYNC's is
    // the WAL's first fsync after the open's commits.
    ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                         StartDcfsMount(spec_));
    // The lookup and the open commit to the cache, so the FSYNC's durable
    // point fsyncs the WAL.
    ASSERT_OK_AND_ASSIGN(
        held_, BackingOpenat(DirFd::kCwd, absl::StrCat(kMnt, "/f"), O_RDONLY));
    ASSERT_THAT(WriteFile(FailFile()), IsOk());

    absl::Status synced = BackingFsync(held_);

    EXPECT_EQ(StatusToErrno(synced), EIO) << synced;
    // The daemon serves nothing after that request: the next FSYNC (always a
    // request) is failed by the connection's end, ECONNABORTED if it was
    // queued before the daemon aborted the connection, ENOTCONN if after
    // (fs/fuse/dev.c: fuse_abort_conn ends the pending ones with
    // -ECONNABORTED; fuse_get_req refuses a new one with -ENOTCONN, Linux
    // v7.3-rc7). A daemon that served on would answer it (EIO, the failure it
    // holds); checked before the wait, so that such a daemon fails the test
    // rather than hang it in Reap.
    absl::Status again_synced = BackingFsync(held_);
    ASSERT_THAT(StatusToErrno(again_synced), AnyOf(ECONNABORTED, ENOTCONN))
        << again_synced;
    ASSERT_OK_AND_ASSIGN(int wait_status, mount->Reap());
    ASSERT_OK_AND_ASSIGN(log_, mount->Log());
    ASSERT_TRUE(WIFEXITED(wait_status)) << wait_status << log_;
    EXPECT_EQ(WEXITSTATUS(wait_status), kMountExitFailure) << log_;
    ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, FailFile(), 0), IsOk());
  }

  // The exit status of fsck.dcfs with `flag` on the database.
  absl::StatusOr<int> Fsck(std::string_view flag) const {
    std::vector<std::string> check = {"fsck.dcfs", std::string(flag), "-o",
                                      absl::StrCat("cache_db=", CacheFile("")),
                                      spec_.source};
    ASSIGN_OR_RETURN(ProgramRun run,
                     RunProgram(kDcfsBinary, check, Capture::kNothing));
    RET_CHECK(WIFEXITED(run.wait_status)) << run.wait_status;
    return WEXITSTATUS(run.wait_status);
  }

  MountSpec spec_;
  FileDescriptor held_;
  // The log of the daemon that the failure ended.
  std::string log_;
};

TEST_F(PoisonCacheTest, AFailedWalFsyncEndsTheDaemonAndTheCacheIsLeftAsItIs) {
  ASSERT_NO_FATAL_FAILURE(FailTheCachesDisk());

  EXPECT_THAT(log_, HasSubstr("reboot"));
  // The dead mount is left, so that no program writes to the directory below
  // it: a new file is refused.
  EXPECT_EQ(StatusToErrno(WriteFile(absl::StrCat(kMnt, "/new"), "x")),
            ENOTCONN);
  std::vector<std::pair<std::string, std::string>> left;
  for (std::string_view suffix : kSuffixes) {
    ASSERT_OK_AND_ASSIGN(std::string bytes,
                         ReadFileToString(CacheFile(suffix)));
    EXPECT_FALSE(bytes.empty()) << suffix;
    left.emplace_back(CacheFile(suffix), std::move(bytes));
  }
  // The held file keeps the mount alive.
  ASSERT_THAT(BackingUmount2(kMnt, MNT_DETACH), IsOk());

  // A start refuses the database, as fsck.dcfs does, and both leave it.
  EXPECT_THAT(StartDcfsMount(spec_),
              StatusIs(_, HasSubstr("the disk of the cache failed")));
  EXPECT_THAT(Fsck("-y"), IsOkAndHolds(kFsckUncorrected));
  for (const auto &[path, bytes] : left) {
    EXPECT_THAT(ReadFileToString(path), IsOkAndHolds(bytes)) << path;
  }

  // Nor does a start take a new database while a program may still write
  // through the dead mount, whose files only the old one knows.
  for (std::string_view suffix : kSuffixes) Remove(CacheFile(suffix));
  EXPECT_THAT(StartDcfsMount(spec_),
              StatusIs(_, HasSubstr("may still write through")));
  // That start left the new one empty, which has nothing of the failure.
  EXPECT_THAT(Fsck("-n"), IsOkAndHolds(kFsckOk));
  ASSERT_THAT(held_.Close(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount(spec_));
  EXPECT_THAT(CompareTrees(kMnt, spec_.source), IsOk());
  EXPECT_THAT(again->Unmount(), IsOk()) << again->Log();
  // And the failure is forgotten with it.
  ASSERT_OK_AND_ASSIGN(again, StartDcfsMount(spec_));
  EXPECT_THAT(again->Unmount(), IsOk()) << again->Log();
}

// The first fsync to fail is one of the stop itself, which serves no request.
TEST_F(PoisonCacheTest, AFailureOfTheStopIsRecordedToo) {
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount(spec_));
  ASSERT_THAT(ReadFileToString(absl::StrCat(kMnt, "/f")), IsOkAndHolds("x"));
  ASSERT_THAT(WriteFile(FailFile()), IsOk());

  EXPECT_THAT(mount->Unmount(), StatusIs(_, HasSubstr("reboot")));

  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, FailFile(), 0), IsOk());
  EXPECT_THAT(StartDcfsMount(spec_),
              StatusIs(_, HasSubstr("the disk of the cache failed")));
}

// After a reboot the cache is one that a power loss left: here only what a
// reboot does to /run is played, as the disk has every write.
TEST_F(PoisonCacheTest, AfterARebootTheCacheIsRecovered) {
  ASSERT_NO_FATAL_FAILURE(FailTheCachesDisk());
  ASSERT_THAT(held_.Close(), IsOk());
  ASSERT_THAT(BackingUmount2(kMnt, 0), IsOk());
  ASSERT_THAT(ForgetCacheFailures(), IsOk());

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again,
                       StartDcfsMount(spec_));

  EXPECT_THAT(CompareTrees(kMnt, spec_.source), IsOk());
  EXPECT_THAT(
      again->Log(),
      IsOkAndHolds(HasSubstr("the last run did not shut down cleanly")));
  EXPECT_THAT(again->Unmount(), IsOk()) << again->Log();
}

}  // namespace
}  // namespace dcfs
