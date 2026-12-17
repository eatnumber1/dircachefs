// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A daemon stopped by SIGTERM leaves its mount (dcfs never unmounts itself),
// and a request made through it while the daemon finishes (its Destroy, its
// final sync) gets ENOTCONN at once, not after the daemon is done. The daemon
// is //dcfs:main_static_hold (dcfs/testonly/ hold_hooks.cc): armed, it stops at
// its first write to the cache database, which its shutdown makes in Destroy,
// and says so on a FIFO; the test makes its request then, and releases the
// daemon after. No timed wait: a request that queued instead would hang the
// test until its own timeout.

#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/stat.h>

#include <cerrno>
#include <csignal>
#include <memory>
#include <string>
#include <string_view>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

// include-cleaner looks for setenv in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the function's header
#include <stdlib.h>

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr std::string_view kHoldDir = "/tmp/hold";
// The cache database's directory: hold_hooks.cc holds the writes under it.
constexpr std::string_view kCacheDir = "/cache";
// guest/init made /mnt.
constexpr std::string_view kMnt = "/mnt";

std::string HoldFile(std::string_view leaf) {
  return absl::StrCat(kHoldDir, "/", leaf);
}

TEST(ShutdownAbortTest, ARequestWhileTheDaemonFinishesGetsEnotconn) {
  constexpr mode_t kFifoMode = 0600;
  ASSERT_THAT(Mkdir(kHoldDir), IsOk());
  for (std::string_view leaf : {"event", "gate"}) {
    ASSERT_THAT(backing::BackingMknodat(DirFd::Cwd(), HoldFile(leaf),
                                        S_IFIFO | kFifoMode, 0),
                IsOk());
  }
  // O_RDWR: neither open waits for the daemon.
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor event,
      backing::BackingOpenat(DirFd::Cwd(), HoldFile("event"), O_RDWR));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor gate,
      backing::BackingOpenat(DirFd::Cwd(), HoldFile("gate"), O_RDWR));
  // The daemon inherits these.
  // NOLINTBEGIN(concurrency-mt-unsafe): the test has no other thread
  ASSERT_EQ(::setenv("DCFS_HOLD_DIR", std::string(kHoldDir).c_str(), 1), 0);
  ASSERT_EQ(
      ::setenv("DCFS_HOLD_CACHE_PREFIX", std::string(kCacheDir).c_str(), 1), 0);
  // NOLINTEND(concurrency-mt-unsafe)

  std::string src = absl::StrCat(TestTmp(), "/src");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(src, "/f"), "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> mount,
      DcfsMount::Start({.source = src,
                        .mountpoint = std::string(kMnt),
                        .cache_db = absl::StrCat(kCacheDir, "/abort.db")}));
  ASSERT_OK_AND_ASSIGN(pid_t daemon, mount->Running());
  // Held open across the shutdown, for reading, so the daemon's Destroy records
  // its attributes in the cache database (DirCacheFS::Destroy,
  // RecordHeldAttrs): the write it stops at.
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held,
      backing::BackingOpenat(DirFd::Cwd(), absl::StrCat(kMnt, "/f"), O_RDONLY));
  char byte = 0;
  ASSERT_THAT(backing::BackingRead(held, &byte, 1), IsOk());

  ASSERT_THAT(WriteFile(HoldFile("armed")), IsOk());
  ASSERT_THAT(syscalls::kill(daemon, SIGTERM), IsOk());
  char reported = 0;
  ASSERT_THAT(backing::BackingRead(event, &reported, 1), IsOk());
  EXPECT_EQ(reported, 'W');
  // Says, in the log, where a test that hangs from here on hung.
  LOG(INFO) << "the daemon stopped at its shutdown's cache write; fsync";
  // The daemon is stopped in its shutdown's first cache write. An fsync is
  // always a request (no cache answers it): its connection is gone.
  absl::Status synced = backing::BackingFsync(held);
  EXPECT_EQ(StatusToErrno(synced), ENOTCONN) << synced;

  // Unarmed, then released: its later writes go through.
  ASSERT_THAT(backing::BackingUnlinkat(DirFd::Cwd(), HoldFile("armed"), 0),
              IsOk());
  char go = 'g';
  ASSERT_THAT(backing::BackingWrite(gate, &go, 1), IsOk());
  ASSERT_OK_AND_ASSIGN(int wait_status, mount->Reap());
  EXPECT_EQ(wait_status, 0) << mount->Log().value_or("");
  // The dead mount, left for umount; the held file keeps it busy.
  EXPECT_THAT(backing::BackingUmount2(kMnt, MNT_DETACH), IsOk());
}

}  // namespace
}  // namespace dcfs
