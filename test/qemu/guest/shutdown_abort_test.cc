// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A daemon stopped by SIGTERM leaves its mount (dcfs never unmounts itself),
// and a request made through it while the daemon finishes (its Destroy, the
// checkpoint of its cache) gets ENOTCONN at once, not after the daemon is
// done. The daemon is //dcfs:main_static_hold (dcfs/testonly/ hold_hooks.cc):
// armed, it stops at its first write to the cache database, which its shutdown
// makes in Destroy, and says so on a FIFO; the test makes its request then,
// and releases the daemon after. No timed wait: a request that queued instead
// would hang the test until its own timeout.

#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/stat.h>

#include <cerrno>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

// include-cleaner looks for the SIG* names in <signal.h>, and for setenv in
// <stdlib.h>, not <csignal> and <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the names' header
#include <signal.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): the function's header
#include <stdlib.h>

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;

// The cache database's directory: hold_hooks.cc holds the writes under it.
constexpr std::string_view kCacheDir = "/cache";
// guest/init made /mnt.
constexpr std::string_view kMnt = "/mnt";

// The hold's two FIFOs, which the daemon reports on and waits at.
struct Holds {
  std::string dir;
  FileDescriptor event;
  FileDescriptor gate;

  std::string File(std::string_view leaf) const {
    return absl::StrCat(dir, "/", leaf);
  }
};

// Makes the hold directory /tmp/hold-`name` and its FIFOs, and tells the
// daemon the test starts where they are (the tests of a binary share a guest).
absl::StatusOr<Holds> MakeHolds(std::string_view name) {
  Holds holds;
  holds.dir = absl::StrCat("/tmp/hold-", name);
  constexpr mode_t kFifoMode = 0600;
  RETURN_IF_ERROR(Mkdir(holds.dir));
  for (std::string_view leaf : {"event", "gate"}) {
    RETURN_IF_ERROR(
        BackingMknodat(DirFd::kCwd, holds.File(leaf), S_IFIFO | kFifoMode, 0));
  }
  // O_RDWR: neither open waits for the daemon.
  ASSIGN_OR_RETURN(holds.event,
                   BackingOpenat(DirFd::kCwd, holds.File("event"), O_RDWR));
  ASSIGN_OR_RETURN(holds.gate,
                   BackingOpenat(DirFd::kCwd, holds.File("gate"), O_RDWR));
  // The daemon inherits these.
  // NOLINTBEGIN(concurrency-mt-unsafe): the test has no other thread
  if (::setenv("DCFS_HOLD_DIR", holds.dir.c_str(), 1) != 0 ||
      ::setenv("DCFS_HOLD_CACHE_PREFIX", std::string(kCacheDir).c_str(), 1) !=
          0) {
    return InternalErrorBuilder() << "setenv failed";
  }
  // NOLINTEND(concurrency-mt-unsafe)
  return holds;
}

TEST(ShutdownAbortTest, ARequestWhileTheDaemonFinishesGetsEnotconn) {
  ASSERT_OK_AND_ASSIGN(Holds holds, MakeHolds("first"));
  FileDescriptor &event = holds.event;
  FileDescriptor &gate = holds.gate;

  std::string src = absl::StrCat(TestTmp(), "/src");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(src, "/f"), "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> mount,
      StartDcfsMount({.source = src,
                      .mountpoint = std::string(kMnt),
                      .cache_db = absl::StrCat(kCacheDir, "/abort.db")}));
  ASSERT_OK_AND_ASSIGN(pid_t daemon, mount->Running());
  // Held open across the shutdown, for reading, so the daemon's Destroy keeps
  // its hold in the cache database (DirCacheFS::Destroy, KeepHolds): the write
  // it stops at.
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held,
      BackingOpenat(DirFd::kCwd, absl::StrCat(kMnt, "/f"), O_RDONLY));
  char byte = 0;
  ASSERT_THAT(BackingRead(held, &byte, 1), IsOk());

  ASSERT_THAT(WriteFile(holds.File("armed")), IsOk());
  ASSERT_THAT(syscalls::kill(daemon, SIGTERM), IsOk());
  char reported = 0;
  ASSERT_THAT(BackingRead(event, &reported, 1), IsOk());
  EXPECT_EQ(reported, 'W');
  // Says, in the log, where a test that hangs from here on hung.
  LOG(INFO) << "the daemon stopped at its shutdown's cache write; fsync";
  // The daemon is stopped in its shutdown's first cache write. An fsync is
  // always a request (no cache answers it): its connection is gone.
  absl::Status synced = BackingFsync(held);
  EXPECT_EQ(StatusToErrno(synced), ENOTCONN) << synced;

  // Unarmed, then released: its later writes go through.
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, holds.File("armed"), 0), IsOk());
  char go = 'g';
  ASSERT_THAT(BackingWrite(gate, &go, 1), IsOk());
  ASSERT_OK_AND_ASSIGN(int wait_status, mount->Reap());
  EXPECT_EQ(wait_status, 0) << mount->Log().value_or("");
  // The dead mount, left for umount; the held file keeps it busy.
  EXPECT_THAT(BackingUmount2(kMnt, MNT_DETACH), IsOk());
}

// The hex mask of a /proc status line (`SigBlk:` or `ShdPnd:`) of `pid`.
absl::StatusOr<uint64_t> SignalMask(pid_t pid, std::string_view line_name) {
  ASSIGN_OR_RETURN(std::string status,
                   ReadFileToString(absl::StrCat("/proc/", pid, "/status")));
  for (std::string_view line : absl::StrSplit(status, '\n')) {
    if (!absl::ConsumePrefix(&line, line_name)) continue;
    uint64_t mask = 0;
    if (!absl::SimpleHexAtoi(absl::StripAsciiWhitespace(line), &mask)) break;
    return mask;
  }
  return InternalErrorBuilder() << "no readable " << line_name << " line";
}

// SIGHUP, SIGINT and SIGTERM as the bits of a mask (proc(5): bit N-1).
constexpr uint64_t kTermination = (uint64_t{1} << (SIGHUP - 1)) |
                                  (uint64_t{1} << (SIGINT - 1)) |
                                  (uint64_t{1} << (SIGTERM - 1));

// A signal that comes while the daemon finishes (row F3201) ends nothing
// and interrupts nothing: the daemon is held at its shutdown's first cache
// write, which a caught signal would release (the hold is a read of a FIFO),
// and the three termination signals are blocked there. The SIGTERM is sent,
// and stays pending (ShdPnd): delivered, it would have run a handler or
// killed the daemon. The hold is taken away (no later write holds) and
// released by the gate's byte alone.
absl::Status SignalWhileFinishing(pid_t daemon, const Holds &holds) {
  char reported = 0;
  RETURN_IF_ERROR(BackingRead(holds.event, &reported, 1).status());
  if (reported != 'W') return InternalErrorBuilder() << "held at " << reported;
  ASSIGN_OR_RETURN(uint64_t blocked, SignalMask(daemon, "SigBlk:"));
  if ((blocked & kTermination) != kTermination) {
    return InternalErrorBuilder()
           << "the termination signals are not blocked in the stop: SigBlk "
           << absl::Hex(blocked);
  }
  RETURN_IF_ERROR(syscalls::kill(daemon, SIGTERM));
  ASSIGN_OR_RETURN(uint64_t pending, SignalMask(daemon, "ShdPnd:"));
  if ((pending & (uint64_t{1} << (SIGTERM - 1))) == 0) {
    return InternalErrorBuilder()
           << "the SIGTERM is not pending: ShdPnd " << absl::Hex(pending);
  }
  RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, holds.File("armed"), 0));
  char go = 'g';
  return BackingWrite(holds.gate, &go, 1).status();
}

TEST(ShutdownAbortTest, ASecondSigtermWhileTheDaemonFinishesChangesNothing) {
  ASSERT_OK_AND_ASSIGN(Holds holds, MakeHolds("second"));
  std::string src = absl::StrCat(TestTmp(), "/second");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(src, "/f"), "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> mount,
      StartDcfsMount({.source = src,
                      .mountpoint = std::string(kMnt),
                      .cache_db = absl::StrCat(kCacheDir, "/second.db"),
                      .flags = {"stderrthreshold=0"}}));
  ASSERT_OK_AND_ASSIGN(pid_t daemon, mount->Running());
  ASSERT_THAT(WriteFile(holds.File("armed")), IsOk());
  ASSERT_THAT(syscalls::kill(daemon, SIGTERM), IsOk());
  ASSERT_THAT(SignalWhileFinishing(daemon, holds), IsOk());
  ASSERT_OK_AND_ASSIGN(int wait_status, mount->Reap());
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  EXPECT_EQ(wait_status, 0) << log;
  EXPECT_THAT(log, HasSubstr("shutdown: clean"));
  EXPECT_THAT(BackingUmount2(kMnt, MNT_DETACH), IsOk());
}

TEST(ShutdownAbortTest, ASigtermAfterAnUnmountChangesNothing) {
  ASSERT_OK_AND_ASSIGN(Holds holds, MakeHolds("unmounted"));
  std::string src = absl::StrCat(TestTmp(), "/unmounted");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> mount,
      StartDcfsMount({.source = src,
                      .mountpoint = std::string(kMnt),
                      .cache_db = absl::StrCat(kCacheDir, "/unmounted.db"),
                      .flags = {"stderrthreshold=0"}}));
  ASSERT_OK_AND_ASSIGN(pid_t daemon, mount->Running());
  ASSERT_THAT(WriteFile(holds.File("armed")), IsOk());
  // A plain FUSE mount gets no DESTROY: the loop ends on ENODEV
  // (docs/design.md, "Shutdown"), and the daemon holds at the cache write
  // of its finish.
  ASSERT_THAT(BackingUmount2(kMnt, 0), IsOk());
  ASSERT_THAT(SignalWhileFinishing(daemon, holds), IsOk());
  ASSERT_OK_AND_ASSIGN(int wait_status, mount->Reap());
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  EXPECT_EQ(wait_status, 0) << log;
  EXPECT_THAT(log, HasSubstr("shutdown: clean"));
}

// The reader of the daemon's log may be gone before the stop is done (`dcfs |
// tee`, ^C reaches both): the lines the stop still writes meet a closed pipe,
// whose SIGPIPE must not kill it before it marks the shutdown clean. The
// daemon is held at its shutdown's first cache write, the reader goes, and the
// daemon goes on: it exits 0, and the next start finds the shutdown clean.
TEST(ShutdownAbortTest, ALogWhoseReaderIsGoneDoesNotEndTheStop) {
  ASSERT_OK_AND_ASSIGN(Holds holds, MakeHolds("reader"));
  std::string src = absl::StrCat(TestTmp(), "/reader");
  ASSERT_THAT(Mkdir(src), IsOk());
  std::string cache_db = absl::StrCat(kCacheDir, "/reader.db");
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount({.source = src,
                                       .mountpoint = std::string(kMnt),
                                       .cache_db = cache_db,
                                       .flags = {"stderrthreshold=0"},
                                       .log_to_socket = true}));
  ASSERT_OK_AND_ASSIGN(pid_t daemon, mount->Running());
  ASSERT_THAT(WriteFile(holds.File("armed")), IsOk());
  ASSERT_THAT(syscalls::kill(daemon, SIGTERM), IsOk());
  char reported = 0;
  ASSERT_THAT(BackingRead(holds.event, &reported, 1), IsOk());
  ASSERT_EQ(reported, 'W');
  ASSERT_THAT(mount->CloseLog(), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, holds.File("armed"), 0), IsOk());
  char go = 'g';
  ASSERT_THAT(BackingWrite(holds.gate, &go, 1), IsOk());
  ASSERT_OK_AND_ASSIGN(int wait_status, mount->Reap());
  EXPECT_EQ(wait_status, 0);
  ASSERT_THAT(BackingUmount2(kMnt, MNT_DETACH), IsOk());

  // The mark: the next start says the last run ended cleanly.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> next,
                       StartDcfsMount({.source = src,
                                       .mountpoint = std::string(kMnt),
                                       .cache_db = cache_db,
                                       .flags = {"stderrthreshold=0"}}));
  ASSERT_OK_AND_ASSIGN(std::string log, next->Log());
  EXPECT_THAT(log, HasSubstr("the last run ended cleanly"));
}

}  // namespace
}  // namespace dcfs
