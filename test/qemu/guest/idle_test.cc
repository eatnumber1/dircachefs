// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A backing disk that nobody needs stays idle, so that it can spin down
// (docs/design.md): with a warm cache and the kernel's caches dropped, dcfs
// answers what a quiet server asks, and runs its own timers, without a request
// to the disk for `--idle_seconds`. The comments name the checks of the shell
// script this replaced.
//
// Not covered: an NFS client that is idle on an export.
#include <fcntl.h>
#include <sys/stat.h>    // IWYU pragma: keep (struct stat)
#include <sys/statfs.h>  // IWYU pragma: keep (struct statfs)

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/daemon_descriptors.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/disk_requests.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/reclaim.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Gt;
using ::testing::SizeIs;

constexpr std::string_view kMnt = "/mnt";
constexpr size_t kDirectories = 20;
constexpr size_t kFilesOfEach = 100;
constexpr size_t kFilesOfBig = 500;
constexpr std::string_view kDeep = "/l1/l2/l3/l4/l5/l6";

// From `--idle_seconds`; none fails the test.
int idle_seconds = 0;

absl::Status MakeFiles(const std::string &directory, size_t count) {
  RETURN_IF_ERROR(Mkdir(directory));
  for (size_t i = 0; i < count; ++i) {
    RETURN_IF_ERROR(WriteFile(absl::StrCat(directory, "/f", i), "contents"));
  }
  return absl::OkStatus();
}

absl::Status MakeTree(const std::string &root) {
  RETURN_IF_ERROR(Mkdir(root));
  for (size_t i = 0; i < kDirectories; ++i) {
    RETURN_IF_ERROR(MakeFiles(absl::StrCat(root, "/d", i), kFilesOfEach));
  }
  RETURN_IF_ERROR(MakeFiles(absl::StrCat(root, "/big"), kFilesOfBig));
  for (size_t end = kDeep.find('/', 1); end != std::string_view::npos;
       end = kDeep.find('/', end + 1)) {
    RETURN_IF_ERROR(Mkdir(absl::StrCat(root, kDeep.substr(0, end))));
  }
  RETURN_IF_ERROR(Mkdir(absl::StrCat(root, kDeep)));
  return WriteFile(absl::StrCat(root, kDeep, "/leaf"));
}

absl::Status Stat(std::string_view path) {
  return BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW).status();
}

// find(1) or, of one directory, `ls -l`: every entry below `root`, looked up.
absl::Status Find(std::string_view root) {
  ASSIGN_OR_RETURN(std::vector<std::string> paths, ListTree(root));
  for (const std::string &path : paths) RETURN_IF_ERROR(Stat(path));
  return absl::OkStatus();
}

// What a quiet server sees in a second.
absl::Status QuietActivity() {
  RETURN_IF_ERROR(syscalls::statfs(kMnt).status());
  RETURN_IF_ERROR(Stat(kMnt));
  constexpr auto kFiles = std::to_array<std::string_view>({"/d0/f0", "/d0/f1"});
  for (std::string_view file : kFiles) {
    RETURN_IF_ERROR(Stat(absl::StrCat(kMnt, file)));
  }
  RETURN_IF_ERROR(Stat(absl::StrCat(kMnt, kDeep, "/leaf")));
  RETURN_IF_ERROR(ListDirectory(absl::StrCat(kMnt, "/d0")).status());
  return ListDirectory(absl::StrCat(kMnt, "/big")).status();
}

class IdleTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_GT(idle_seconds, 0) << "no --idle_seconds";
    ASSERT_THAT(CountInto(daemon_.counters), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string mounts, ReadProcFile("/proc/self/mounts"));
    ASSERT_OK_AND_ASSIGN(disk_, DiskMountedAt(mounts, TestTmp()));
    ASSERT_THAT(MakeTree(source_), IsOk());
    ASSERT_THAT(DropCaches(source_), IsOk());
    ASSERT_OK_AND_ASSIGN(mount_,
                         StartDcfsMount({.source = source_,
                                         .mountpoint = std::string(kMnt),
                                         .cache_db = "/cache/idle.db"}));
    ASSERT_OK_AND_ASSIGN(daemon_.pid, mount_->Running());
  }

  void TearDown() override {
    // no-reclaim.
    EXPECT_THAT(NothingReclaimed(), IsOk());
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  absl::StatusOr<DiskRequests> Requests() const {
    return RequestsOfQuietDisk(disk_,
                               [] { return ReadProcFile("/proc/diskstats"); });
  }

  std::string source_ = absl::StrCat(TestTmp(), "/src");
  std::string disk_;
  DaemonCounters daemon_ = {.counters = "/tmp/counters",
                            .mount = std::string(kMnt)};
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

TEST_F(IdleTest, AQuietServerLeavesTheDiskIdle) {
  // warm-find.
  ASSERT_THAT(Find(kMnt), IsOk());
  std::string written = absl::StrCat(kMnt, "/written");
  ASSERT_THAT(WriteFile(written, "written\n"), IsOk());
  // The create's sync point comes now and not in the window.
  ASSERT_THAT(
      RunCommand({"/test/data/testutil", "sync-point", std::string(kMnt), "--",
                  "/bin/ls", std::string(kMnt)}),
      IsOk());
  // Held, so that the kernel does not forget it before the window.
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::kCwd, written, O_PATH));
  // The freeze in it finishes what xfs would write later: its log is covered
  // by two transactions, at the next two runs of its timer.
  ASSERT_THAT(DropCachesQuiesced(source_), IsOk());
  ASSERT_THAT(ForgetsRead(kMnt), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> descriptors,
                       OpenDescriptors(daemon_));
  ASSERT_OK_AND_ASSIGN(DiskRequests before, Requests());

  // written-forgotten: at the last FORGET of a file that was written, dcfs
  // reads its attributes again (docs/design.md, "mmap after close"), from the
  // inode that its descriptor holds, so not from the disk, and closes that. The
  // caches are dropped twice: a dentry used lately survives the first drop.
  ASSERT_THAT(held.Close(), IsOk());
  for (int i = 0; i < 2; ++i) {
    ASSERT_THAT(WriteStringToFile("/proc/sys/vm/drop_caches", "2"), IsOk());
  }
  ASSERT_THAT(ForgetsRead(kMnt), IsOk());
  EXPECT_THAT(OpenDescriptors(daemon_),
              IsOkAndHolds(SizeIs(descriptors.size() - 1)));

  // quiet-activity, backing-idle.
  // cannot signal: time is the subject, and a request that never comes raises
  // no event. The window bounds how late a timer of dcfs may fire.
  for (int second = 0; second < idle_seconds; ++second) {
    ASSERT_THAT(QuietActivity(), IsOk()) << "after " << second << " s";
    absl::SleepFor(absl::Seconds(1));
  }
  ASSERT_OK_AND_ASSIGN(DiskRequests after, Requests());
  EXPECT_EQ(after.reads, before.reads);
  EXPECT_EQ(after.writes, before.writes);
  // daemon-still-alive.
  EXPECT_THAT(mount_->Alive(), IsOk());

  // counters-live: the counters see a read of the disk.
  ASSERT_THAT(DropCaches(source_), IsOk());
  ASSERT_OK_AND_ASSIGN(DiskRequests cold, Requests());
  ASSERT_THAT(Find(absl::StrCat(source_, "/big")), IsOk());
  ASSERT_OK_AND_ASSIGN(DiskRequests read, Requests());
  EXPECT_THAT(read.reads, Gt(cold.reads));
}

}  // namespace
}  // namespace dcfs

int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  ::testing::InitGoogleTest(&argc, argv);
  for (std::string_view argument :
       dcfs::SpanOf(argv, static_cast<size_t>(argc)).subspan(1)) {
    if (absl::ConsumePrefix(&argument, "--idle_seconds=") &&
        !absl::SimpleAtoi(argument, &dcfs::idle_seconds)) {
      return 2;
    }
  }
  return RUN_ALL_TESTS();
}
