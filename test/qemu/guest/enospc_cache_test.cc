// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The filesystem of the cache database has no space left (docs/design.md, "The
// write-through protocol" and "Sync points"): SQLite's SQLITE_FULL. A request
// fails with ENOSPC, or is answered rightly without a record: dcfs serves
// nothing wrong, and with space again, after a restart, everything is served
// as the backing filesystem has it.
#include <fcntl.h>
#include <linux/fs.h>    // FIFREEZE, FITHAW
#include <sys/socket.h>  // IWYU pragma: keep (AF_UNIX)

#include <cerrno>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep (FIFREEZE's)
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/fill_filesystem.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/reclaim.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AnyOf;
using ::testing::ContainerEq;
using ::testing::ContainsRegex;
using ::testing::HasSubstr;

constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kTestutil = "/test/data/testutil";
constexpr std::string_view kCache = "/tmp/cache";

std::string Outcome(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

std::string Lookup(const std::string &path) {
  return Outcome(syscalls::stat(path).status());
}

// The names in a directory, or the errno.
std::string Names(const std::string &path) {
  absl::StatusOr<std::vector<std::string>> names = ListDirectory(path);
  if (!names.ok()) return Outcome(names.status());
  return absl::StrJoin(*names, " ");
}

class EnospcCacheTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
    writeback_.emplace(std::move(quiet));
    RemoveAll(kCache);
    ASSERT_THAT(MakeDirectory(kCache), IsOk());
    ASSERT_THAT(BackingMount("/dev/vdc", kCache, "ext4", 0, nullptr), IsOk());
    ASSERT_THAT(CountInto(daemon_.counters), IsOk());
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(Mkdir(Backing("/d")), IsOk());
    ASSERT_THAT(WriteFile(Backing("/d/keep"), "keep\n"), IsOk());
    ASSERT_OK_AND_ASSIGN(backing_,
                         BackingOpenat(DirFd::kCwd, source_, O_RDONLY));
    ASSERT_THAT(Start(), IsOk());
    ASSERT_THAT(ListTree(kMnt).status(), IsOk());
  }

  void TearDown() override {
    EXPECT_THAT(NothingReclaimed(), IsOk());
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
    EXPECT_THAT(BackingUmount2(kCache, 0), IsOk());
  }

  absl::Status Start() {
    ASSIGN_OR_RETURN(
        mount_,
        DcfsMount::Start({.source = source_,
                          .mountpoint = std::string(kMnt),
                          .cache_db = absl::StrCat(kCache, "/", name_)}));
    ASSIGN_OR_RETURN(daemon_.pid, mount_->Running());
    return absl::OkStatus();
  }

  // Kills dcfs, which leaves its dirty set as it is, and starts it again. It
  // recovers that, and serves what the backing filesystem has.
  void ExpectRecoveryAfterACrash() {
    ASSERT_THAT(mount_->Crash(), IsOk());
    ASSERT_THAT(Start(), IsOk());
    EXPECT_THAT(mount_->Log(),
                IsOkAndHolds(ContainsRegex("recovered [1-9][0-9]* dirty")));
    ExpectServedAsBacking();
  }

  void ExpectServedAsBacking() {
    ASSERT_THAT(DropCaches(source_), IsOk());
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> backing, Snapshot(source_));
    EXPECT_THAT(Snapshot(kMnt), IsOkAndHolds(ContainerEq(backing)));
  }

  static absl::Status FillCache() { return FillFilesystem(kFill); }
  static absl::Status FreeCache() {
    RemoveAll(kFill);
    ASSIGN_OR_RETURN(FileDescriptor cache,
                     BackingOpenat(DirFd::kCwd, kCache, O_RDONLY));
    return BackingSyncfs(cache);
  }

  // Runs `change`, a change through dcfs, and fills the cache's filesystem
  // while the change waits in its phase 2: phase 1 is durable then, and phase 3
  // finds no space. The outcome of `change`.
  absl::StatusOr<std::string> WithPhase3OutOfSpace(
      absl::AnyInvocable<absl::Status()> change) {
    ASSIGN_OR_RETURN(auto ends, syscalls::socketpair(
                                    AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
    // Before `thaw`, as its end waits for the change.
    std::future<absl::StatusOr<std::string>> outcome;
    RETURN_IF_ERROR(BackingIoctl<FIFREEZE>(backing_, 0).status());
    std::optional thaw = absl::MakeCleanup(
        [this] { EXPECT_THAT(BackingIoctl<FITHAW>(backing_, 0), IsOk()); });
    // In a process of its own, which waitheld watches.
    outcome = std::async(std::launch::async, [&] {
      return InChild([&]() -> absl::StatusOr<std::string> {
        pid_t pid = syscalls::getpid();
        RETURN_IF_ERROR(BackingWrite(ends.first, &pid, sizeof(pid)).status());
        return Outcome(change());
      });
    });
    pid_t client = 0;
    RETURN_IF_ERROR(BackingRead(ends.second, &client, sizeof(client)).status());
    RETURN_IF_ERROR(
        RunCommand({std::string(kTestutil), "waitheld",
                    absl::StrCat(daemon_.pid), source_, absl::StrCat(client)}));
    RETURN_IF_ERROR(FillCache());
    thaw.reset();
    return outcome.get();
  }

  static std::string Served(std::string_view path) {
    return absl::StrCat(kMnt, path);
  }
  std::string Backing(std::string_view path) const {
    return absl::StrCat(source_, path);
  }

  static constexpr char kFill[] = "/tmp/cache/fill";
  std::string name_ =
      ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::string source_ = absl::StrCat(TestTmp(), "/", name_);
  DaemonCounters daemon_ = {.counters = absl::StrCat("/tmp/", name_),
                            .mount = std::string(kMnt)};
  std::optional<QuietWriteback> writeback_;
  FileDescriptor backing_;
  std::unique_ptr<DcfsMount> absl_nullable mount_;
};

// The durable commit of phase 1 fails, so the backing filesystem is not
// touched.
TEST_F(EnospcCacheTest, AChangeWithNoRoomForPhase1Fails) {
  ASSERT_THAT(FillCache(), IsOk());
  EXPECT_EQ(Outcome(WriteFile(Served("/d/new"))), "ENOSPC");
  EXPECT_EQ(Lookup(Backing("/d/new")), "ENOENT");
  EXPECT_THAT(Names(Served("/d")), AnyOf("keep", "ENOSPC"));

  ASSERT_THAT(FreeCache(), IsOk());
  ASSERT_THAT(mount_->Alive(), IsOk());
  EXPECT_THAT(WriteFile(Served("/d/after")), IsOk());
  EXPECT_EQ(Lookup(Backing("/d/after")), "ok");
  EXPECT_EQ(Lookup(Served("/d/after")), "ok");
  ASSERT_THAT(mount_->Unmount(), IsOk());
  ASSERT_THAT(Start(), IsOk());
  ExpectServedAsBacking();
}

// The attributes stay unknown, and a listing, which reads them, is right though
// it cannot record them either.
TEST_F(EnospcCacheTest, AReleaseCannotRecordTheAttributes) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held,
      syscalls::open(Served("/d/held"), O_CREAT | O_WRONLY, kModeBits));
  ASSERT_THAT(FillCache(), IsOk());
  EXPECT_THAT(held.Close(), IsOk());
  ASSERT_THAT(WaitForReleases(daemon_), IsOk());
  EXPECT_EQ(Names(Served("/d")), "held keep");
  ASSERT_THAT(FreeCache(), IsOk());
}

// The create happened, so it is answered with EEXIST: at any other error the
// kernel keeps the negative entry of the LOOKUP before it, and says "no such
// file" of a file that is there.
TEST_F(EnospcCacheTest, ACreateWithNoRoomForPhase3IsThere) {
  EXPECT_THAT(WithPhase3OutOfSpace([] { return WriteFile(Served("/d/new")); }),
              IsOkAndHolds("EEXIST"));
  EXPECT_THAT(mount_->Log(),
              IsOkAndHolds(HasSubstr(
                  "Could not complete a create that reached the backing")));
  EXPECT_EQ(Lookup(Backing("/d/new")), "ok");
  // From the kernel's own caches, then from dcfs.
  EXPECT_THAT(Lookup(Served("/d/new")), AnyOf("ok", "ENOSPC"));
  ASSERT_THAT(DropCaches(source_), IsOk());
  EXPECT_THAT(Lookup(Served("/d/new")), AnyOf("ok", "ENOSPC"));
  EXPECT_THAT(Names(Served("/d")), AnyOf("keep new", "ENOSPC"));
  ASSERT_THAT(FreeCache(), IsOk());
  ExpectRecoveryAfterACrash();
}

// It is answered as done, so the kernel moves its own entries.
TEST_F(EnospcCacheTest, ARenameWithNoRoomForPhase3IsDone) {
  EXPECT_THAT(WithPhase3OutOfSpace([] {
                return syscalls::rename(Served("/d/keep"), Served("/d/moved"));
              }),
              IsOkAndHolds("ok"));
  EXPECT_EQ(Names(Backing("/d")), "moved");
  EXPECT_THAT(Lookup(Served("/d/moved")), AnyOf("ok", "ENOSPC"));
  EXPECT_THAT(Lookup(Served("/d/keep")), AnyOf("ENOENT", "ENOSPC"));
  ASSERT_THAT(DropCaches(source_), IsOk());
  EXPECT_THAT(Names(Served("/d")), AnyOf("moved", "ENOSPC"));
  ASSERT_THAT(FreeCache(), IsOk());
  ExpectRecoveryAfterACrash();
}

// The backing filesystem is synced and the dirty set cannot be cleared: the
// request goes on, and the dirty set is there for the recovery.
TEST_F(EnospcCacheTest, ASyncPointKeepsTheDirtySet) {
  ASSERT_THAT(WriteFile(Served("/d/new")), IsOk());
  ASSERT_THAT(FillCache(), IsOk());
  EXPECT_THAT(RunCommand({std::string(kTestutil), "sync-point",
                          std::string(kMnt), "--", "/bin/ls", Served("/d")}),
              IsOk());
  // It was tried: without this, no sync point at all would pass too.
  EXPECT_THAT(mount_->Log(),
              IsOkAndHolds(ContainsRegex("sync point.*(ENOSPC|full)")));
  EXPECT_THAT(Names(Served("/d")), AnyOf("keep new", "ENOSPC"));
  ASSERT_THAT(FreeCache(), IsOk());
  ExpectRecoveryAfterACrash();
  EXPECT_THAT(WriteFile(Served("/d/after")), IsOk());
  EXPECT_EQ(Lookup(Backing("/d/after")), "ok");
}

}  // namespace
}  // namespace dcfs
