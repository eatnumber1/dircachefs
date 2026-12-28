// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The backing filesystem frozen (FIFREEZE: fsfreeze, an LVM snapshot) under a
// running dcfs, which serves one request at a time (docs/design.md, "A backing
// filesystem that is frozen or stalled"). While no change is held, dcfs answers
// what its cache or a read of the backing filesystem can, and a write through
// passthrough waits in its client alone. A change holds the daemon in its
// backing call, with its record unknown and dirty, and every request behind it.
// After the thaw all of them end, and what dcfs serves is what the backing
// filesystem has. A request that is wrongly held is a guest that hangs until
// its limit.
#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/socket.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)
// NOLINTNEXTLINE(modernize-deprecated-headers): <csignal> lacks SIGTERM.
#include <signal.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/functional/any_invocable.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/faulty_disks_test.h"
#include "test/qemu/guest/frozen_request.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::ContainsRegex;
using ::testing::Ge;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr std::string_view kUnclean = "did not shut down cleanly";
constexpr std::string_view kUnknownNames =
    "SELECT count(*) FROM dentries WHERE state = 'unknown'";
constexpr size_t kBigSize = 65536;
constexpr off_t kSmallSize = 10;
constexpr mode_t kPrivate = 0600;

class FaultFreezeTest : public FaultyDisksTest {
 protected:
  FaultFreezeTest() : FaultyDisksTest(DCFS_BACKING_FSTYPE) {}

  // Three directories that dcfs has listed, and the attributes of their files.
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(FaultyDisksTest::SetUp());
    ASSERT_THAT(Mkdir(Backing("/d1")), IsOk());
    ASSERT_THAT(Mkdir(Backing("/d2")), IsOk());
    ASSERT_THAT(WriteFile(Backing("/d1/a"), "aaaa\n"), IsOk());
    ASSERT_THAT(WriteFile(Backing("/d1/b"), "bbbbbbb\n"), IsOk());
    ASSERT_THAT(WriteFile(Backing("/d1/big"), std::string(kBigSize, 'z')),
                IsOk());
    ASSERT_THAT(WriteFile(Backing("/d2/c"), "cccc\n"), IsOk());
    ASSERT_THAT(WriteFile(Backing("/d2/d"), "dddd\n"), IsOk());
    ASSERT_THAT(Mkdir(Backing("/d3")), IsOk());
    ASSERT_THAT(WriteFile(Backing("/d3/e"), "eeee\n"), IsOk());
    syscalls::sync();
    ASSERT_THAT(CountInto(daemon_.counters), IsOk());
    ASSERT_NO_FATAL_FAILURE(StartCounted());
    ASSERT_THAT(ListTree(kFaultyMount), IsOk());
  }

  void StartCounted() {
    ASSERT_THAT(Start(), IsOk());
    ASSERT_OK_AND_ASSIGN(daemon_.pid, mount_->Running());
  }

  // The kernel forgets every name, so the next request for one reaches the
  // daemon; then the backing filesystem is frozen.
  absl::StatusOr<FrozenFilesystem> FreezeWithNothingCached() const {
    RETURN_IF_ERROR(DropCaches(kFaultySource));
    RETURN_IF_ERROR(WaitForForgets(daemon_));
    return FrozenFilesystem::Freeze(std::string(kFaultySource));
  }

  DaemonCounters daemon_ = {.counters = "/tmp/counters",
                            .mount = std::string(kFaultyMount)};
};

TEST_F(FaultFreezeTest, WhatNeedsNoWriteIsAnswered) {
  std::unique_ptr<HeldChange> write;
  ASSERT_OK_AND_ASSIGN(FrozenFilesystem frozen, FreezeWithNothingCached());
  EXPECT_EQ(Lookup(Served("/d1/a")), "ok");
  EXPECT_EQ(Names(Served("/d1")), "a b big");
  EXPECT_EQ(Lookup(Served("/d1/nope")), "ENOENT");
  EXPECT_THAT(ReadFileToString(Served("/d1/big")),
              IsOkAndHolds(std::string(kBigSize, 'z')));
  EXPECT_THAT(ReadFileToString(Served("/d1/b")), IsOkAndHolds("bbbbbbb\n"));
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor open,
        BackingOpenat(DirFd::kCwd, Served("/d1/a"), O_WRONLY | O_APPEND));
    EXPECT_THAT(open.Close(), IsOk());
  }

  ASSERT_OK_AND_ASSIGN(
      write, HeldChange::Start([]() -> absl::Status {
        ASSIGN_OR_RETURN(
            FileDescriptor file,
            BackingOpenat(DirFd::kCwd, Served("/d1/a"), O_WRONLY | O_APPEND));
        return BackingWrite(file, "x\n", 2).status();
      }));
  ASSERT_THAT(write->AwaitClientHeld(std::string(kFaultyMount)), IsOk());
  // Names that the kernel has not looked up since the freeze.
  EXPECT_EQ(Lookup(Served("/d2/c")), "ok");
  EXPECT_EQ(Names(Served("/d2")), "c d");
  EXPECT_FALSE(write->Ended());

  ASSERT_THAT(frozen.Thaw(), IsOk());
  EXPECT_THAT(write->Outcome(), IsOkAndHolds("ok"));
  EXPECT_THAT(ReadFileToString(Backing("/d1/a")), IsOkAndHolds("aaaa\nx\n"));
  ExpectServedWithTimes();
}

class FaultFreezeChangeTest : public FaultFreezeTest {
 protected:
  // Counts the row that says that nothing is known of a name.
  static std::string UnknownName(std::string_view name) {
    return absl::StrCat(kUnknownNames, " AND name = CAST('", name,
                        "' AS BLOB)");
  }

  // Counts the row that says the same of the attributes of d1/big.
  absl::StatusOr<std::string> UnknownAttributesOfBig() const {
    ASSIGN_OR_RETURN(struct stat big, syscalls::stat(Backing("/d1/big")));
    return absl::StrCat(
        "SELECT count(*) FROM inodes WHERE attrs_valid = 0 AND backing_ino = ",
        big.st_ino);
  }

  // `make` holds the daemon while the backing filesystem is frozen, and is done
  // after the thaw. `unknown` counts the one row that `make` makes unknown.
  void ExpectHeldUntilTheThaw(const std::string &unknown,
                              absl::AnyInvocable<absl::Status()> make) {
    ASSERT_THAT(CountInCache(unknown), IsOkAndHolds(0));
    std::unique_ptr<HeldChange> change;
    std::unique_ptr<HeldChange> read;
    ASSERT_OK_AND_ASSIGN(FrozenFilesystem frozen, FreezeWithNothingCached());
    ASSERT_OK_AND_ASSIGN(change, HeldChange::Start(std::move(make)));
    ASSERT_THAT(change->AwaitHeld(daemon_.pid, std::string(kFaultySource)),
                IsOk());
    EXPECT_THAT(CountInCache(unknown), IsOkAndHolds(1));
    EXPECT_THAT(CountInCache("SELECT count(*) FROM dirty"),
                IsOkAndHolds(Ge(1)));

    // It asks for what the cache has, in a directory that the change does not
    // lock.
    ASSERT_OK_AND_ASSIGN(read, HeldChange::Start([] {
                           return syscalls::stat(Served("/d3/e")).status();
                         }));
    ASSERT_THAT(read->AwaitQueued(/*requests=*/2), IsOk());
    // It looks for a while: a read that dcfs answered would have ended.
    EXPECT_THAT(change->AwaitHeld(daemon_.pid, std::string(kFaultySource)),
                IsOk());
    EXPECT_FALSE(read->Ended());
    EXPECT_FALSE(change->Ended());

    ASSERT_THAT(frozen.Thaw(), IsOk());
    EXPECT_THAT(change->Outcome(), IsOkAndHolds("ok"));
    EXPECT_THAT(read->Outcome(), IsOkAndHolds("ok"));
    ExpectServedWithTimes();
    EXPECT_THAT(CountInCache(unknown), IsOkAndHolds(0));
    EXPECT_THAT(CountInCache(kUnknownNames), IsOkAndHolds(0));
  }
};

TEST_F(FaultFreezeChangeTest, ACreateIsHeld) {
  ExpectHeldUntilTheThaw(UnknownName("new"),
                         [] { return WriteFile(Served("/d2/new")); });
}

TEST_F(FaultFreezeChangeTest, AMkdirIsHeld) {
  ExpectHeldUntilTheThaw(UnknownName("m"),
                         [] { return Mkdir(Served("/d2/m")); });
}

TEST_F(FaultFreezeChangeTest, AnUnlinkIsHeld) {
  ExpectHeldUntilTheThaw(UnknownName("c"),
                         [] { return syscalls::unlink(Served("/d2/c")); });
}

TEST_F(FaultFreezeChangeTest, ARenameIsHeld) {
  ExpectHeldUntilTheThaw(UnknownName("b"), [] {
    return syscalls::rename(Served("/d1/b"), Served("/d1/b2"));
  });
}

TEST_F(FaultFreezeChangeTest, AChmodIsHeld) {
  ASSERT_OK_AND_ASSIGN(std::string unknown, UnknownAttributesOfBig());
  ExpectHeldUntilTheThaw(
      unknown, [] { return syscalls::chmod(Served("/d1/big"), kPrivate); });
}

TEST_F(FaultFreezeChangeTest, ASetxattrIsHeld) {
  ASSERT_OK_AND_ASSIGN(std::string unknown, UnknownAttributesOfBig());
  ExpectHeldUntilTheThaw(unknown, [] {
    constexpr std::array<uint8_t, 1> kValue = {'v'};
    return BackingSetxattr(Served("/d1/big"), "user.k", kValue, 0);
  });
}

TEST_F(FaultFreezeChangeTest, ATruncateIsHeld) {
  ASSERT_OK_AND_ASSIGN(std::string unknown, UnknownAttributesOfBig());
  ExpectHeldUntilTheThaw(
      unknown, [] { return BackingTruncate(Served("/d1/big"), kSmallSize); });
}

// The shutdown asks nothing of the backing filesystem.
TEST_F(FaultFreezeTest, ASigtermWithNoChangeHeldNeedsNoThaw) {
  ASSERT_THAT(WriteFile(Served("/d2/t1")), IsOk());
  ASSERT_OK_AND_ASSIGN(FrozenFilesystem frozen, FreezeWithNothingCached());
  ASSERT_THAT(StopDcfsMount(*mount_, kFaultyMount), IsOk());
  ASSERT_THAT(frozen.Thaw(), IsOk());
  ASSERT_NO_FATAL_FAILURE(StartCounted());
  EXPECT_THAT(mount_->Log(), IsOkAndHolds(Not(HasSubstr(kUnclean))));
  EXPECT_EQ(Lookup(Served("/d2/t1")), "ok");
  ExpectServedWithTimes();
}

// A process that has a new file open for writing until Close().
class Writer {
 public:
  static absl::StatusOr<std::unique_ptr<Writer> absl_nonnull> Open(
      std::string path) {
    ASSIGN_OR_RETURN(auto ends, syscalls::socketpair(
                                    AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
    ASSIGN_OR_RETURN(
        std::unique_ptr<HeldChange> process,
        HeldChange::Start([file_path = std::move(path),
                           end = std::move(ends.second)]() -> absl::Status {
          ASSIGN_OR_RETURN(FileDescriptor file,
                           BackingOpenat(DirFd::kCwd, file_path,
                                         O_WRONLY | O_CREAT | O_EXCL, 0644));
          char byte = 'o';
          RETURN_IF_ERROR(BackingWrite(end, &byte, 1).status());
          return BackingRead(end, &byte, 1).status();
        }));
    char byte = 0;
    RETURN_IF_ERROR(BackingRead(ends.first, &byte, 1).status());
    return std::unique_ptr<Writer>(
        new Writer(std::move(process), std::move(ends.first)));
  }

  ~Writer() {
    if (open_) LogIfFailed(Close(), "ending the writer");
  }
  Writer(const Writer &) = delete;
  Writer &operator=(const Writer &) = delete;
  Writer(Writer &&) = delete;
  Writer &operator=(Writer &&) = delete;

  absl::Status Close() {
    open_ = false;
    RETURN_IF_ERROR(BackingWrite(end_, "c", 1).status());
    return process_->Outcome().status();
  }

 private:
  Writer(std::unique_ptr<HeldChange> absl_nonnull process, FileDescriptor end)
      : process_(std::move(process)), end_(std::move(end)) {}

  std::unique_ptr<HeldChange> absl_nonnull process_;
  FileDescriptor end_;
  bool open_ = true;
};

// The daemon ends after the thaw, with the change recorded. The file that is
// still open is a writer that the stop cannot end (docs/design.md, "The stop's
// proof"), so the stop is not a clean one, and the next start recovers the two
// rows of the run: the directory and the file.
TEST_F(FaultFreezeTest, ASigtermWaitsForAHeldChange) {
  std::unique_ptr<HeldChange> rename;
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Writer> writer,
                       Writer::Open(Served("/d2/to-be-held")));
  ASSERT_OK_AND_ASSIGN(FrozenFilesystem frozen,
                       FrozenFilesystem::Freeze(std::string(kFaultySource)));
  ASSERT_OK_AND_ASSIGN(rename, HeldChange::Start([] {
                         return syscalls::rename(Served("/d2/to-be-held"),
                                                 Served("/d2/held"));
                       }));
  std::string source(kFaultySource);
  ASSERT_THAT(rename->AwaitHeld(daemon_.pid, source), IsOk());
  ASSERT_THAT(syscalls::kill(daemon_.pid, SIGTERM), IsOk());
  EXPECT_THAT(rename->AwaitHeld(daemon_.pid, source), IsOk());
  EXPECT_THAT(mount_->Alive(), IsOk());

  ASSERT_THAT(frozen.Thaw(), IsOk());
  ASSERT_OK_AND_ASSIGN(int status, mount_->Reap());
  LOG(INFO) << "the stopped daemon's wait status: " << status;
  // Whether the rename is answered is a race with the stop.
  EXPECT_THAT(rename->Outcome(), IsOk());
  EXPECT_THAT(mount_->Log(),
              IsOkAndHolds(AllOf(
                  HasSubstr("clean shutdown incomplete"),
                  HasSubstr("A file is still open for writing through the "
                            "mount;"))));
  EXPECT_THAT(writer->Close(), IsOk());
  ASSERT_THAT(BackingUmount2(kFaultyMount, MNT_DETACH), IsOk());
  EXPECT_EQ(Names(Backing("/d2")), "c d held");

  ASSERT_NO_FATAL_FAILURE(StartCounted());
  EXPECT_THAT(mount_->Log(), IsOkAndHolds(ContainsRegex(absl::StrCat(
                                 kUnclean, ".*recovered 2 dirty cache"))));
  EXPECT_EQ(Lookup(Served("/d2/held")), "ok");
  ExpectServedWithTimes();
}

}  // namespace
}  // namespace dcfs
