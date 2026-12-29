// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Rows F3014 and F3038 on a real mount: what a stop leaves of the files
// written in the run. Each that no program can store to any more it records
// from the descriptor it holds (NoOpenFileLeft in dcfs/backing.h), and the
// next start and the stat after it read nothing of it; one that a mapping
// can still store to stays held, and the next start distrusts it. On each
// tested kernel (kernel_facts_lease_test has the facts), over ext4, xfs and
// btrfs. (The device's requests in these stops are counted by the spin-up
// ratchet, guest/spinup_ratchet_test.cc.)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/socket.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/backing_probes.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::Pair;
using ::testing::UnorderedElementsAre;

// chosen: a few files, each counted.
constexpr int kFiles = 4;

// What the daemon logs at a stop that recorded every file written in the run,
// w0 to w3 and m, and at one that left m held (DirCacheFS::
// EndHoldsNothingCanStoreTo), and at a start that keeps files for a dead
// connection (DirCacheFS::KeepForDeadConnections).
constexpr std::string_view kAllRecorded = "shutdown: recorded 5 of 5 files";
constexpr std::string_view kOneHeld = "shutdown: recorded 4 of 5 files";
constexpr std::string_view kKept =
    "FUSE connection(s) of earlier runs of this cache live on";

size_t PageSize() { return static_cast<size_t>(sysconf(_SC_PAGESIZE)); }

// A served tree with the files w0 to w3 and m, the counters of the daemon
// that serves it, and the backing's paths.
class StopProofTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string tag =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    spec_ = {.source = absl::StrCat(TestTmp(), "/", tag, "_src"),
             .mountpoint = absl::StrCat(TestTmp(), "/", tag, "_mnt"),
             .cache_db = absl::StrCat("/cache/", tag, ".db"),
             .flags = {"stderrthreshold=0"}};
    ASSERT_THAT(Mkdir(spec_.source), IsOk());
    ASSERT_THAT(Mkdir(spec_.mountpoint), IsOk());
    for (int i = 0; i < kFiles; ++i) {
      ASSERT_THAT(WriteStringToFile(Backing(absl::StrCat("w", i)), "old"),
                  IsOk());
    }
    ASSERT_THAT(WriteStringToFile(Backing("m"), "mapped"), IsOk());
  }

  std::string Backing(std::string_view name) const {
    return absl::StrCat(spec_.source, "/", name);
  }
  std::string Served(std::string_view name) const {
    return absl::StrCat(spec_.mountpoint, "/", name);
  }

  // Starts a daemon, counting into a file of its own.
  void StartDaemon() {
    counters_.counters = absl::StrCat(TestTmp(), "/counters", ++starts_);
    ASSERT_THAT(CountInto(counters_.counters), IsOk());
    ASSERT_OK_AND_ASSIGN(daemon_, StartDcfsMount(spec_));
    ASSERT_OK_AND_ASSIGN(counters_.pid, daemon_->Running());
    counters_.mount = spec_.mountpoint;
  }

  // Writes and closes each of w0 to w3, the daemon's RELEASEs waited for.
  void WriteTheFiles() {
    for (int i = 0; i < kFiles; ++i) {
      ASSERT_THAT(WriteStringToFile(Served(absl::StrCat("w", i)), "new"),
                  IsOk());
    }
    ASSERT_THAT(WaitForReleases(counters_), IsOk());
  }

  // Maps m through the mount for writing and closes it; the mapping goes at
  // `mapping_`'s end, or by Unmap.
  void MapAndClose() {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         syscalls::open(Served("m"), O_RDWR));
    ASSERT_OK_AND_ASSIGN(
        mapping_, syscalls::mmap(nullptr, PageSize(), PROT_READ | PROT_WRITE,
                                 MAP_SHARED, fd, 0));
    ASSERT_THAT(fd.Close(), IsOk());
    ASSERT_THAT(WaitForReleases(counters_), IsOk());
  }
  // A store through it, written back so that the backing's times are final.
  void StoreThroughTheMapping(char c) {
    static_cast<char *>(mapping_)[0] = c;
    ASSERT_THAT(syscalls::msync(mapping_, PageSize(), MS_SYNC), IsOk());
  }
  void Unmap() {
    if (void *mapping = std::exchange(mapping_, nullptr); mapping != nullptr) {
      ASSERT_THAT(syscalls::munmap(mapping, PageSize()), IsOk());
    }
  }

  // Writes to w0, or reads it, and closes it, but its RELEASE goes only with
  // `in_flight_`: a descriptor in a socket's queue is a reference to the open
  // file, whose end sends no FLUSH, which would wait for the daemon.
  void WriteAndHoldTheReleaseBack() {
    ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                         syscalls::open(Served("w0"), O_WRONLY));
    ASSERT_THAT(BackingWrite(file, "later", 5), IsOk());
    HoldTheReleaseBack(std::move(file));
  }
  void ReadAndHoldTheReleaseBack() {
    ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                         syscalls::open(Served("w0"), O_RDONLY));
    std::array<char, 1> byte = {};
    ASSERT_THAT(BackingRead(file, byte.data(), byte.size()), IsOk());
    HoldTheReleaseBack(std::move(file));
  }
  void HoldTheReleaseBack(FileDescriptor file) {
    ASSERT_OK_AND_ASSIGN(auto sockets,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    std::array<std::byte, 1> byte = {};
    std::array<const FileDescriptor *, 1> passed = {&file};
    ASSERT_THAT(syscalls::sendmsg(sockets.first, byte, passed), IsOk());
    ASSERT_THAT(file.Close(), IsOk());
    in_flight_ = std::move(sockets);
  }

  // Ends the connection through fusectl, the mount left there.
  void AbortTheConnection() const {
    ASSERT_OK_AND_ASSIGN(struct stat root, syscalls::stat(spec_.mountpoint));
    std::string fusectl = absl::StrCat(spec_.mountpoint, "_fusectl");
    ASSERT_THAT(Mkdir(fusectl), IsOk());
    ASSERT_THAT(BackingMount("fusectl", fusectl, "fusectl", 0, nullptr),
                IsOk());
    absl::Cleanup unmount_fusectl = [&fusectl] {
      EXPECT_THAT(BackingUmount2(fusectl, 0), IsOk());
    };
    ASSERT_THAT(
        WriteStringToFile(
            absl::StrCat(fusectl, "/", minor(root.st_dev), "/abort"), "1"),
        IsOk());
  }

  // The daemon has ended with `writer`, on w0, still open: its stop is not
  // clean, and what is written after it is served by the next start.
  void ExpectTheWriterKeepsTheStopFromBeingClean(FileDescriptor writer) {
    ASSERT_THAT(daemon_->Reap(), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string log, daemon_->Log());
    EXPECT_THAT(log, HasSubstr("A file is still open for writing"));
    EXPECT_THAT(log, Not(HasSubstr("shutdown: clean")));
    ASSERT_THAT(BackingWrite(writer, "after the stop", 14), IsOk());
    // ENOTCONN from FUSE_FLUSH on the dead mount's connection.
    EXPECT_THAT(OkIfErrno(writer.Close(), ENOTCONN), IsOk());
    // EINVAL when the caller already lazily unmounted spec_.mountpoint.
    ASSERT_THAT(OkIfErrno(BackingUmount2(spec_.mountpoint, MNT_DETACH), EINVAL),
                IsOk());
    ASSERT_NO_FATAL_FAILURE(StartDaemon());
    ASSERT_NO_FATAL_FAILURE(ExpectServedAsBacked());
  }

  // Every served file's size, blocks and times are the backing's.
  void ExpectServedAsBacked() {
    for (const std::string &name : names_) {
      ASSERT_OK_AND_ASSIGN(struct stat served, syscalls::stat(Served(name)));
      ASSERT_OK_AND_ASSIGN(struct stat backing, syscalls::stat(Backing(name)));
      EXPECT_EQ(served.st_size, backing.st_size) << name;
      EXPECT_EQ(served.st_blocks, backing.st_blocks) << name;
      EXPECT_EQ(absl::TimeFromTimespec(served.st_atim),
                absl::TimeFromTimespec(backing.st_atim))
          << name;
      EXPECT_EQ(absl::TimeFromTimespec(served.st_mtim),
                absl::TimeFromTimespec(backing.st_mtim))
          << name;
      EXPECT_EQ(absl::TimeFromTimespec(served.st_ctim),
                absl::TimeFromTimespec(backing.st_ctim))
          << name;
    }
  }

  // The first stat of each of `names` costs the daemon a LOOKUP and no
  // backing call.
  void ExpectTheStatsReadNothing(const std::vector<std::string> &names) {
    absl::StatusOr<Costs> stats = CostsOf(counters_, [&]() -> absl::Status {
      for (const std::string &name : names) {
        RETURN_IF_ERROR(syscalls::stat(Served(name)).status());
      }
      return absl::OkStatus();
    });
    ASSERT_THAT(stats, IsOk());
    EXPECT_THAT(WithoutForgets(*stats),
                UnorderedElementsAre(Pair("request.LOOKUP", names.size())));
  }

  // The daemon has ended by itself, orderly, and logged `said`.
  void ExpectItStopped(std::string_view said) {
    ASSERT_OK_AND_ASSIGN(int wait_status, daemon_->Reap());
    EXPECT_TRUE(WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == 0)
        << "wait status " << wait_status;
    ASSERT_OK_AND_ASSIGN(std::string log, daemon_->Log());
    EXPECT_THAT(log, HasSubstr(said));
    EXPECT_THAT(log, HasSubstr("shutdown: clean"));
  }

  void TearDown() override {
    Unmap();
    if (daemon_ != nullptr && daemon_->Running().ok()) {
      EXPECT_THAT(daemon_->Unmount(), IsOk());
    }
  }

  const std::vector<std::string> names_ = {"w0", "w1", "w2", "w3", "m"};
  MountSpec spec_;
  DaemonCounters counters_;
  std::unique_ptr<DaemonMount> daemon_;
  void *mapping_ = nullptr;
  // WriteAndHoldTheReleaseBack's sockets.
  std::optional<std::pair<FileDescriptor, FileDescriptor>> in_flight_;
  int starts_ = 0;
};

// The common case: files written and closed, one of them stored to through a
// mapping after its close, the mapping gone; a plain umount. The stop records
// each, so the start and each file's first stat make no backing call, and
// the store after the last close is served.
TEST_F(StopProofTest, AfterAPlainUmountNoStatReadsTheBacking) {
  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_NO_FATAL_FAILURE(WriteTheFiles());
  ASSERT_NO_FATAL_FAILURE(MapAndClose());
  ASSERT_NO_FATAL_FAILURE(StoreThroughTheMapping('M'));
  ASSERT_NO_FATAL_FAILURE(Unmap());
  ASSERT_THAT(daemon_->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, daemon_->Log());
  EXPECT_THAT(log, HasSubstr(kAllRecorded));

  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_NO_FATAL_FAILURE(ExpectTheStatsReadNothing(names_));
  ASSERT_NO_FATAL_FAILURE(ExpectServedAsBacked());
}

// The connection aborted through fusectl while a mapping lives: the stop
// leaves the mapped file held (formal/known_bugs/stop_ends_live_holds). The
// start finds the dead connection, and a store through the mapping after it
// is served.
TEST_F(StopProofTest, AMappingThatOutlivesTheStopKeepsItsFileHeld) {
  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_NO_FATAL_FAILURE(WriteTheFiles());
  ASSERT_NO_FATAL_FAILURE(MapAndClose());
  ASSERT_NO_FATAL_FAILURE(AbortTheConnection());
  ASSERT_NO_FATAL_FAILURE(ExpectItStopped(kOneHeld));
  ASSERT_THAT(BackingUmount2(spec_.mountpoint, MNT_DETACH), IsOk());

  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_OK_AND_ASSIGN(std::string log, daemon_->Log());
  EXPECT_THAT(log, HasSubstr(absl::StrCat("1 ", kKept)));
  ASSERT_NO_FATAL_FAILURE(ExpectServedAsBacked());
  ASSERT_NO_FATAL_FAILURE(StoreThroughTheMapping('A'));
  ASSERT_NO_FATAL_FAILURE(ExpectServedAsBacked());
}

// A lazy unmount with a mapping alive ends nothing yet: the daemon serves on
// until the mapping's munmap takes the superblock, and only then stops,
// with what was stored meanwhile in its records.
TEST_F(StopProofTest, ALazyUnmountsStopComesWithTheMappingsEnd) {
  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_NO_FATAL_FAILURE(WriteTheFiles());
  ASSERT_NO_FATAL_FAILURE(MapAndClose());
  ASSERT_THAT(BackingUmount2(spec_.mountpoint, MNT_DETACH), IsOk());
  ASSERT_THAT(daemon_->Alive(), IsOk());
  ASSERT_NO_FATAL_FAILURE(StoreThroughTheMapping('L'));
  ASSERT_NO_FATAL_FAILURE(Unmap());
  ASSERT_NO_FATAL_FAILURE(ExpectItStopped(kAllRecorded));

  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_NO_FATAL_FAILURE(ExpectTheStatsReadNothing(names_));
  ASSERT_NO_FATAL_FAILURE(ExpectServedAsBacked());
}

// A SIGTERM leaves the mount there, dead. The stop records the files that no
// mapping is left of, so the start after the umount reads nothing of them,
// and distrusts the mapped one alone: what the mapping stored after the stop
// is served.
TEST_F(StopProofTest, ASignalsStopLeavesOnlyTheMappedFileHeld) {
  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_NO_FATAL_FAILURE(WriteTheFiles());
  ASSERT_NO_FATAL_FAILURE(MapAndClose());
  ASSERT_THAT(RunCommand({"/bin/kill", "-TERM", absl::StrCat(counters_.pid)}),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectItStopped(kOneHeld));
  ASSERT_NO_FATAL_FAILURE(StoreThroughTheMapping('S'));
  ASSERT_NO_FATAL_FAILURE(Unmap());
  ASSERT_THAT(BackingUmount2(spec_.mountpoint, 0), IsOk());

  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_NO_FATAL_FAILURE(ExpectTheStatsReadNothing({"w0", "w1", "w2", "w3"}));
  ASSERT_NO_FATAL_FAILURE(ExpectServedAsBacked());
}

// `umount -f`, as systemd-shutdown's last pass unmounts, aborts the
// connection before it unmounts (fs/fuse/inode.c:fuse_umount_begin), so the
// daemon may stop while the superblock is still there: the stop is orderly,
// and as no mapping is left it records every file all the same.
TEST_F(StopProofTest, AfterAForcedUmountNoStatReadsTheBacking) {
  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_NO_FATAL_FAILURE(WriteTheFiles());
  ASSERT_NO_FATAL_FAILURE(MapAndClose());
  ASSERT_NO_FATAL_FAILURE(Unmap());
  ASSERT_THAT(BackingUmount2(spec_.mountpoint, MNT_FORCE), IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectItStopped(kAllRecorded));

  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_NO_FATAL_FAILURE(ExpectTheStatsReadNothing(names_));
  ASSERT_NO_FATAL_FAILURE(ExpectServedAsBacked());
}

// The RELEASE of a close is a background request, and an ordinary umount
// ends the connection with no DESTROY, which drops a RELEASE still queued
// (fs/fuse/inode.c:fuse_conn_destroy). A daemon held up over both never reads
// it, but the superblock is gone (SuperblockProbe), so no file is open: the
// stop is clean and records the file, and the start reads nothing.
TEST_F(StopProofTest, AReleaseTheUmountDroppedLeavesNoFileOpen) {
  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_NO_FATAL_FAILURE(WriteTheFiles());
  ASSERT_NO_FATAL_FAILURE(WriteAndHoldTheReleaseBack());
  ASSERT_THAT(daemon_->Stop(), IsOk());
  in_flight_.reset();
  absl::Status unmounted = BackingUmount2(spec_.mountpoint, 0);
  ASSERT_THAT(daemon_->Continue(), IsOk());
  ASSERT_THAT(unmounted, IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectItStopped("shutdown: recorded 4 of 4 files"));

  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_NO_FATAL_FAILURE(ExpectTheStatsReadNothing({"w0", "w1", "w2", "w3"}));
  ASSERT_NO_FATAL_FAILURE(ExpectServedAsBacked());
}

// A daemon stopped by a signal reads no request more, so a RELEASE queued by
// then is never read, a reader's or a writer's. No program has the file open,
// so the stop ends its hold (DirCacheFS::NoProgramHasOpen), with what the
// program left of it, and is clean, and the start after it makes no more
// backing calls than one with nothing left to it.
class UnreadReleaseTest : public StopProofTest {
 protected:
  void ExpectItCostsTheStartNothing();
};
void UnreadReleaseTest::ExpectItCostsTheStartNothing() {
  ASSERT_THAT(daemon_->Stop(), IsOk());
  absl::Status told =
      RunCommand({"/bin/kill", "-TERM", absl::StrCat(counters_.pid)});
  in_flight_.reset();
  ASSERT_THAT(daemon_->Continue(), IsOk());
  ASSERT_THAT(told, IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectItStopped(
      "shutdown: 1 of 1 files counted as open have no program"));
  ASSERT_THAT(BackingUmount2(spec_.mountpoint, 0), IsOk());

  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_OK_AND_ASSIGN(int64_t calls, Counter(counters_, kBackingCalls));
  ASSERT_NO_FATAL_FAILURE(ExpectTheStatsReadNothing({"w0"}));
  ASSERT_NO_FATAL_FAILURE(ExpectServedAsBacked());
  ASSERT_THAT(daemon_->Unmount(), IsOk());
  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  EXPECT_THAT(Counter(counters_, kBackingCalls),
              absl_testing::IsOkAndHolds(calls));
}

TEST_F(UnreadReleaseTest, AReaders) {
  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_NO_FATAL_FAILURE(ReadAndHoldTheReleaseBack());
  ExpectItCostsTheStartNothing();
}

TEST_F(UnreadReleaseTest, AWriters) {
  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_NO_FATAL_FAILURE(WriteAndHoldTheReleaseBack());
  ExpectItCostsTheStartNothing();
}

// The connection's end alone says nothing of the kind: aborted through
// fusectl, it ends the daemon with the file really open
// (formal/known_bugs/stop_trusts_abort).
TEST_F(StopProofTest, AnAbortWithAWriterLeftIsNotClean) {
  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       syscalls::open(Served("w0"), O_WRONLY));
  ASSERT_NO_FATAL_FAILURE(AbortTheConnection());
  ASSERT_NO_FATAL_FAILURE(
      ExpectTheWriterKeepsTheStopFromBeingClean(std::move(writer)));
}

// Nor does a stop by a signal after a lazy unmount, which leaves the mount to
// its open file.
TEST_F(StopProofTest, ASignalAfterALazyUmountWithAWriterLeftIsNotClean) {
  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                       syscalls::open(Served("w0"), O_WRONLY));
  ASSERT_THAT(BackingUmount2(spec_.mountpoint, MNT_DETACH), IsOk());
  ASSERT_THAT(RunCommand({"/bin/kill", "-TERM", absl::StrCat(counters_.pid)}),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(
      ExpectTheWriterKeepsTheStopFromBeingClean(std::move(writer)));
}

// Over an overlayfs a mapping is not seen by the question the stop asks
// (kernel_facts_lease_test), so the stop asks nothing and every written file
// stays held: what the mapping stored after it is served.
TEST_F(StopProofTest, OverAnOverlayfsEveryWrittenFileStaysHeld) {
  std::string base = spec_.source;
  ASSERT_OK_AND_ASSIGN(spec_.source, Overlay(TestTmp(), "overlaid", base));
  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_NO_FATAL_FAILURE(WriteTheFiles());
  ASSERT_NO_FATAL_FAILURE(MapAndClose());
  ASSERT_THAT(RunCommand({"/bin/kill", "-TERM", absl::StrCat(counters_.pid)}),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectItStopped("shutdown: recorded 0 of 5 files"));
  ASSERT_NO_FATAL_FAILURE(StoreThroughTheMapping('O'));
  ASSERT_NO_FATAL_FAILURE(Unmap());
  ASSERT_THAT(BackingUmount2(spec_.mountpoint, 0), IsOk());

  ASSERT_NO_FATAL_FAILURE(StartDaemon());
  ASSERT_NO_FATAL_FAILURE(ExpectServedAsBacked());
  ASSERT_THAT(daemon_->Unmount(), IsOk());
  EXPECT_THAT(BackingUmount2(spec_.source, 0), IsOk());
}

}  // namespace
}  // namespace dcfs
