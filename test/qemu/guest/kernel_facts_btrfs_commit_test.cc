// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a process can wait on for a btrfs transaction commit, pinned
// (docs/plan/notes/F1287-events.md): BTRFS_IOC_FS_INFO names the newest
// transaction, BTRFS_IOC_WAIT_SYNC of that transid returns at its commit
// without bringing the commit forward, WAIT_SYNC of 0 does not wait for a
// transaction that is only running, and none of this needs a capability.
//
// Citations are path:symbol in Linux v6.18. The file system is the test's own
// btrfs (vdb, test/qemu/BUILD.bazel "kernel_facts_btrfs_commit_test"), which
// nothing else writes: dcfs is not mounted, because its syncfs would commit.
//
// The subject of the first test is when a commit happens, so it reads the
// clock, and only for a lower bound: the commit thread leaves a running
// transaction alone until it is `commit=` seconds old, counted in whole
// seconds (fs/btrfs/disk-io.c:transaction_kthread), so a commit that arrives
// at least `commit=` - 1 seconds after the transaction began was not brought
// forward. Load can only lengthen that time.

// No proof: tried crux-llvm and TLA+, which cannot execute the Linux kernel's
// btrfs transaction and timestamp code; only running the calls shows it.
#include <bits/time.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/magic.h>
#include <linux/stat.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/statfs.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <iterator>
#include <string>
#include <string_view>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/device_id.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/tracefs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;

constexpr std::string_view kInstance = "dcfs_btrfs_commit";
// chosen: short enough for a weekly test to sit through, long enough that a
// commit brought forward arrives well before it.
constexpr int kShortCommitSeconds = 5;
// chosen: longer than the test's timeout, so the commit thread commits nothing
// while a test that mounts with it runs.
constexpr int kNoNaturalCommitSeconds = 3600;
// chosen: one page, what a read of trace_pipe returns at most.
constexpr size_t kReadSize = 4096;
constexpr std::string_view kGenerationKey = "gen=";

absl::StatusOr<absl::Duration> MonotonicNow() {
  ASSIGN_OR_RETURN(struct timespec now,
                   syscalls::clock_gettime(CLOCK_MONOTONIC));
  return absl::DurationFromTimespec(now);
}

// BTRFS_IOC_FS_INFO with the generation asked for: the file system's id and
// fs_info->generation, which is the running transaction's id while one runs
// (fs/btrfs/ioctl.c:btrfs_ioctl_fs_info,
// fs/btrfs/transaction.c:join_transaction).
absl::StatusOr<btrfs_ioctl_fs_info_args> FsInfo(const FileDescriptor &fd) {
  btrfs_ioctl_fs_info_args args = {};
  args.flags = BTRFS_FS_INFO_FLAG_GENERATION;
  RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_FS_INFO>(fd, &args).status());
  if ((args.flags & BTRFS_FS_INFO_FLAG_GENERATION) == 0) {
    return absl::UnimplementedError("FS_INFO gave no generation");
  }
  return args;
}

absl::StatusOr<uint64_t> Generation(const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(btrfs_ioctl_fs_info_args args, FsInfo(fd));
  return args.generation;
}

// The file system's id as the kernel prints it with %pU, 8-4-4-4-12 hex digits
// (lib/vsprintf.c:uuid_string): SourceIdentity::ToString renders a uuid that
// way.
absl::StatusOr<std::string> Fsid(const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(btrfs_ioctl_fs_info_args args, FsInfo(fd));
  SourceIdentity id;
  static_assert(sizeof(args.fsid) == sizeof(id.uuid));
  std::copy(std::begin(args.fsid), std::end(args.fsid), id.uuid.begin());
  return id.ToString();
}

absl::Status WaitSync(const FileDescriptor &fd, uint64_t transid) {
  return BackingIoctl<BTRFS_IOC_WAIT_SYNC>(fd, &transid).status();
}

absl::StatusOr<uint64_t> StartSync(const FileDescriptor &fd) {
  uint64_t transid = 0;
  RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_START_SYNC>(fd, &transid).status());
  return transid;
}

// The lines of the instance's trace_pipe that report a btrfs commit. read(2)
// blocks until the ring buffer has an event
// (Documentation/trace/ftrace.rst, "trace_pipe").
class CommitEvents {
 public:
  absl::Status Open() {
    ASSIGN_OR_RETURN(
        pipe_, BackingOpenat(DirFd::kCwd, TracefsPath(kInstance, "trace_pipe"),
                             O_RDONLY));
    return absl::OkStatus();
  }

  void Close() { pipe_ = FileDescriptor(); }

  // The next commit event's line, once there is one.
  absl::StatusOr<std::string> Next() {
    while (true) {
      size_t end = pending_.find('\n');
      if (end != std::string::npos) {
        std::string line = pending_.substr(0, end);
        pending_.erase(0, end + 1);
        if (absl::StrContains(line, "btrfs_transaction_commit: ")) return line;
        continue;
      }
      std::array<char, kReadSize> buf = {};
      ASSIGN_OR_RETURN(size_t n, BackingRead(pipe_, buf.data(), buf.size()));
      if (n == 0) return absl::InternalError("trace_pipe ended");
      pending_.append(buf.data(), n);
    }
  }

 private:
  FileDescriptor pipe_;
  std::string pending_;
};

// The generation of an event line: "... gen=N", the end of the line before
// Linux 7.2 and followed by " in_fsync=I state=S(NAME)" from it on
// (889ad3845a8c "btrfs: tracepoints: add in_fsync field to transaction commit
// event", v7.2-rc1; include/trace/events/btrfs.h:btrfs_transaction_commit).
absl::StatusOr<uint64_t> EventGeneration(std::string_view line) {
  size_t at = line.rfind(kGenerationKey);
  uint64_t generation = 0;
  std::string_view rest = at == std::string_view::npos
                              ? std::string_view()
                              : line.substr(at + kGenerationKey.size());
  if (at == std::string_view::npos ||
      !absl::SimpleAtoi(rest.substr(0, rest.find(' ')), &generation)) {
    return absl::InternalError(absl::StrCat("no generation in: ", line));
  }
  return generation;
}

// The test's btrfs, its root open, and its commit events.
class BtrfsCommitFactsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(TestTmp()));
    ASSERT_EQ(static_cast<uint32_t>(fs.f_type), BTRFS_SUPER_MAGIC);
    ASSERT_OK_AND_ASSIGN(
        root_, BackingOpenat(DirFd::kCwd, TestTmp(), O_RDONLY | O_DIRECTORY));
  }

  void TearDown() override {
    events_.Close();  // An open trace_pipe keeps the instance.
    RemoveInstance(kInstance);
  }

  // Remounts with commit=`seconds`, commits what there is, and only then
  // starts to record commits: BTRFS_IOC_SYNC commits in the calling task
  // (fs/btrfs/super.c:btrfs_sync_fs), which has traced the event by the time
  // the call returns, so no event of an earlier commit is still to come. The
  // remount wakes the commit thread (fs/btrfs/super.c:btrfs_reconfigure), so
  // the new interval holds from here.
  void Start(int seconds) {
    ASSERT_THAT(BackingMount(nullptr, TestTmp(), nullptr, MS_REMOUNT,
                             absl::StrCat("commit=", seconds).c_str()),
                IsOk());
    ASSERT_THAT(BackingIoctl<BTRFS_IOC_SYNC>(root_), IsOk());
    ASSERT_THAT(NewInstance(kInstance), IsOk());
    ASSERT_THAT(
        Write(TracefsPath(kInstance,
                          "events/btrfs/btrfs_transaction_commit/enable"),
              "1"),
        IsOk());
    ASSERT_THAT(events_.Open(), IsOk());
  }

  // Changes the file system: a new directory under the root.
  static absl::Status Change(std::string_view name) {
    return Mkdir(absl::StrCat(
        TestTmp(), "/",
        ::testing::UnitTest::GetInstance()->current_test_info()->name(), "_",
        name));
  }

  // Makes a change in a transaction that did not exist when this was called,
  // and returns that transaction's id.
  absl::StatusOr<uint64_t> BeginTransaction() {
    ASSIGN_OR_RETURN(uint64_t before, Generation(root_));
    RETURN_IF_ERROR(Change("first"));
    ASSIGN_OR_RETURN(uint64_t transid, Generation(root_));
    if (transid <= before) {
      return absl::InternalError(
          absl::StrCat("generation ", transid, " did not pass ", before));
    }
    return transid;
  }

  // The next commit event is of this file system and of `transid` or later
  // (the event carries fs_info->generation as it is when traced, which may
  // already be the next transaction's), and `kthread` committed it.
  void ExpectNextCommitByKthread(uint64_t transid) {
    ASSERT_OK_AND_ASSIGN(std::string line, events_.Next());
    ASSERT_OK_AND_ASSIGN(std::string fsid, Fsid(root_));
    EXPECT_THAT(line, HasSubstr(fsid));
    EXPECT_THAT(line, HasSubstr("btrfs-transacti"));
    EXPECT_THAT(EventGeneration(line), IsOkAndHolds(::testing::Ge(transid)));
  }

  FileDescriptor root_;
  CommitEvents events_;
};

// Waiting for the running transaction's id returns when the commit thread
// commits it on its own schedule (fs/btrfs/transaction.c:btrfs_wait_for_commit
// waits for a listed transaction whatever its state).
TEST_F(BtrfsCommitFactsTest, WaitingForTheRunningTransidDoesNotForceIt) {
  ASSERT_NO_FATAL_FAILURE(Start(kShortCommitSeconds));
  ASSERT_OK_AND_ASSIGN(absl::Duration before, MonotonicNow());
  ASSERT_OK_AND_ASSIGN(uint64_t transid, BeginTransaction());

  ASSERT_THAT(WaitSync(root_, transid), IsOk());

  ASSERT_OK_AND_ASSIGN(absl::Duration after, MonotonicNow());
  // lower bound: the commit thread waits for its interval, and load adds to it.
  EXPECT_GE(after - before, absl::Seconds(kShortCommitSeconds - 1));
  ExpectNextCommitByKthread(transid);
}

// With transid 0 the ioctl waits only for a transaction whose commit has
// started (fs/btrfs/transaction.c:btrfs_wait_for_commit), although its caller
// comments "wait for the current transaction"
// (fs/btrfs/ioctl.c:btrfs_ioctl_wait_sync). An id no transaction has yet is
// EINVAL.
TEST_F(BtrfsCommitFactsTest, ZeroDoesNotWaitForARunningTransaction) {
  ASSERT_NO_FATAL_FAILURE(Start(kNoNaturalCommitSeconds));
  ASSERT_OK_AND_ASSIGN(uint64_t transid, BeginTransaction());

  EXPECT_THAT(WaitSync(root_, 0), IsOk());

  // A change made now joins the same transaction: it had not been committed.
  ASSERT_THAT(Change("second"), IsOk());
  EXPECT_THAT(Generation(root_), IsOkAndHolds(transid));
  EXPECT_EQ(StatusToErrno(WaitSync(root_, transid + 1)), EINVAL);
}

// START_SYNC commits the running transaction at once, through the same thread
// (fs/btrfs/transaction.c:btrfs_commit_transaction_async), so the event alone
// does not say whether a commit was forced. With nothing running it returns the
// last committed id and starts nothing
// (fs/btrfs/ioctl.c:btrfs_ioctl_start_sync).
TEST_F(BtrfsCommitFactsTest, StartSyncForcesACommitAndStartsNoTransaction) {
  ASSERT_NO_FATAL_FAILURE(Start(kNoNaturalCommitSeconds));
  ASSERT_OK_AND_ASSIGN(uint64_t transid, BeginTransaction());

  EXPECT_THAT(StartSync(root_), IsOkAndHolds(transid));

  EXPECT_THAT(WaitSync(root_, transid), IsOk());
  ExpectNextCommitByKthread(transid);
  EXPECT_THAT(StartSync(root_), IsOkAndHolds(transid));
  EXPECT_THAT(Generation(root_), IsOkAndHolds(transid));
  EXPECT_THAT(WaitSync(root_, 0), IsOk());
}

// None of the four ioctls checks a capability (Linux v6.18
// fs/btrfs/ioctl.c:btrfs_ioctl; the note has the version scope): a user who
// holds a descriptor of a directory can read the generation (FS_INFO), force a
// commit (START_SYNC) and wait for it (WAIT_SYNC). The child calls these
// three; BTRFS_IOC_SYNC is not tried.
TEST_F(BtrfsCommitFactsTest, AnUnprivilegedUserMayForceAndAwaitACommit) {
  ASSERT_NO_FATAL_FAILURE(Start(kNoNaturalCommitSeconds));
  ASSERT_OK_AND_ASSIGN(uint64_t transid, BeginTransaction());
  Identity alice = {.uid = kAliceUid, .gid = kAliceGid, .groups = {}};

  EXPECT_THAT(InChild(
                  [&]() -> absl::StatusOr<std::string> {
                    ASSIGN_OR_RETURN(uint64_t generation, Generation(root_));
                    ASSIGN_OR_RETURN(uint64_t started, StartSync(root_));
                    RETURN_IF_ERROR(WaitSync(root_, started));
                    return absl::StrCat(generation, " ", started);
                  },
                  alice),
              IsOkAndHolds(absl::StrCat(transid, " ", transid)));

  ExpectNextCommitByKthread(transid);
}

// Under MS_LAZYTIME, a time-only change on btrfs still joins a transaction
// (fs/btrfs/inode.c:btrfs_update_time calls btrfs_dirty_inode): dcfs relies on
// this to skip per-file fsync on lazytime btrfs mounts
// (dcfs/backing.cc:LookForHeldTimes).
TEST_F(BtrfsCommitFactsTest, ATimeChangeUnderLazytimeStartsATransaction) {
  ASSERT_NO_FATAL_FAILURE(Start(kNoNaturalCommitSeconds));
  std::string path = absl::StrCat(TestTmp(), "/lazytime_atime");
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor created,
        BackingOpenat(DirFd::kCwd, path, O_CREAT | O_EXCL | O_RDWR, 0600));
    ASSERT_THAT(BackingPwrite(created, "x", 1, 0), IsOkAndHolds(1u));
  }
  // chosen: an epoch time well before now so atime < mtime triggers an atime
  // update under relatime without waiting on the clock.
  constexpr time_t kPastAtime = 1'000'000'000;
  struct timespec times[2] = {
      {.tv_sec = kPastAtime, .tv_nsec = 0},
      {.tv_sec = 0, .tv_nsec = UTIME_OMIT},
  };
  ASSERT_THAT(BackingUtimensat(DirFd::kCwd, path, times, 0), IsOk());
  std::string options = absl::StrCat("commit=", kNoNaturalCommitSeconds);
  ASSERT_THAT(BackingMount(nullptr, TestTmp(), nullptr,
                           MS_REMOUNT | MS_LAZYTIME, options.c_str()),
              IsOk());
  absl::Cleanup clear_lazytime = [&] {
    EXPECT_THAT(
        BackingMount(nullptr, TestTmp(), nullptr, MS_REMOUNT, options.c_str()),
        IsOk());
  };
  ASSERT_OK_AND_ASSIGN(
      struct statx root_stx,
      BackingStatx(root_, "", AT_EMPTY_PATH, STATX_MNT_ID_UNIQUE));
  ASSERT_NE(root_stx.stx_mnt_id, 0u);
  ASSERT_OK_AND_ASSIGN(uint32_t sb_flags,
                       syscalls::statmount_sb_flags(root_stx.stx_mnt_id));
  ASSERT_NE(sb_flags & MS_LAZYTIME, 0u);

  ASSERT_THAT(BackingIoctl<BTRFS_IOC_SYNC>(root_), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t before, Generation(root_));

  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  char byte = 0;
  ASSERT_THAT(BackingPread(fd, &byte, 1, 0), IsOkAndHolds(1u));
  ASSERT_OK_AND_ASSIGN(struct statx after_stx,
                       BackingStatx(fd, "", AT_EMPTY_PATH, STATX_ATIME));
  ASSERT_GT(after_stx.stx_atime.tv_sec, kPastAtime)
      << "the read did not update atime";
  EXPECT_THAT(Generation(root_), IsOkAndHolds(::testing::Gt(before)));
}

}  // namespace
}  // namespace dcfs
