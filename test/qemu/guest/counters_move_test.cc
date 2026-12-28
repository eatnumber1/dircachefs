// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every counter of a real daemon's counters file (dcfs/testonly/cost_counter.h)
// moves. Many checks say that a count stayed at 0: that no request came, that
// nothing was written. Such a 0 says something only if the counter would have
// moved, and a line that is there says nothing of whether anybody still counts
// into it. So this test makes a daemon do everything that is counted, and then
// asks each line of the file. What cannot be moved here is named with its
// reason, exactly: a 0 of such a counter is empty, and one that moves after
// all fails the test too.
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/stat.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::UnorderedElementsAreArray;

constexpr std::string_view kMnt = "/mnt/dcfs";
constexpr std::string_view kCounters = "/tmp/counters";
// Not a count of what happened but of the work the daemon has to do now: 0 or
// not by when it is read, so no reading of it is judged.
// //dcfs/testonly:cost_counter_test has its values.
constexpr std::string_view kWorkLeft = "work_left";
constexpr mode_t kMode = 0644;
constexpr mode_t kPrivate = 0600;

// The counters that nothing here moves, each with its reason and, where there
// is one, the test in which it moves: only there does a 0 of it say something.
const std::pair<std::string_view, std::string_view> kStill[] = {
    // By FUSE passthrough the kernel reads and writes the file itself.
    {"READ", "//test/qemu:stacked_backing_test, where dcfs serves the bytes"},
    {"WRITE", "//test/qemu:stacked_backing_test, where dcfs serves the bytes"},
    {"FLUSH",
     "//test/qemu:dcfs_passthrough_write_requests_test, where dcfs serves the "
     "bytes: a passthrough open asks for none"},
    {"ACCESS",
     "never sent: the mount has default_permissions "
     "(fs/fuse/dir.c:fuse_permission, Linux v6.18)"},
    {"OTHER",
     "an opcode dcfs does not know: the kernels of the tests send none"},
    {"ok.FORGET", "FUSE has no reply for it"},
    {"ok.BATCH_FORGET", "FUSE has no reply for it"},
    {"dead_connections_gone", "//test/qemu:destroy_open_file_test"},
    {"root_lookups", "//test/qemu:kernel_facts_fuse_test, by a file handle"},
};

std::vector<std::string> StillNames() {
  std::vector<std::string> names;
  for (const auto &[name, reason] : kStill) {
    if (name.find_first_of("._") != std::string_view::npos) {
      names.emplace_back(name);
      continue;
    }
    for (std::string_view kind : {"request.", "ended.", "ok."}) {
      names.push_back(absl::StrCat(kind, name));
    }
  }
  return names;
}

std::string At(std::string_view name) { return absl::StrCat(kMnt, "/", name); }

// The names in the counters file, less those of `moved`: what still reads 0. A
// name that reads another value goes into `moved`.
absl::StatusOr<absl::btree_set<std::string>> StillZero(
    absl::btree_set<std::string> &moved) {
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(kCounters));
  absl::btree_set<std::string> zero;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    std::pair<std::string_view, std::string_view> kv =
        absl::StrSplit(line, ' ');
    int64_t value = 0;
    if (!absl::SimpleAtoi(kv.second, &value)) {
      return InvalidArgumentErrorBuilder() << "no number: " << line;
    }
    if (value != 0) moved.emplace(kv.first);
    if (kv.first == kWorkLeft) continue;
    // A sanitizer's build does not count these.
    if (!kDaemonCounts && kv.first.starts_with("io.")) continue;
    if (!moved.contains(kv.first)) zero.emplace(kv.first);
  }
  if (zero.empty() && moved.empty()) {
    return NotFoundErrorBuilder() << "no counters in " << kCounters;
  }
  return zero;
}

// The operations on names and on what a name shows.
absl::Status UseNames() {
  RETURN_IF_ERROR(Mkdir(At("dir")));
  RETURN_IF_ERROR(WriteFile(At("dir/file"), "data"));
  RETURN_IF_ERROR(syscalls::symlink("file", At("dir/symlink")));
  RETURN_IF_ERROR(syscalls::readlink(At("dir/symlink")).status());
  RETURN_IF_ERROR(
      BackingMknodat(DirFd::kCwd, At("dir/fifo"), S_IFIFO | kMode, 0));
  RETURN_IF_ERROR(BackingLinkat(DirFd::kCwd, At("dir/file"), DirFd::kCwd,
                                At("dir/link"), 0));
  RETURN_IF_ERROR(syscalls::rename(At("dir/link"), At("dir/renamed")));
  RETURN_IF_ERROR(syscalls::unlink(At("dir/renamed")));
  RETURN_IF_ERROR(Mkdir(At("dir/empty")));
  RETURN_IF_ERROR(syscalls::rmdir(At("dir/empty")));
  RETURN_IF_ERROR(syscalls::chmod(At("dir/file"), kPrivate));
  RETURN_IF_ERROR(ListDirectory(At("dir")).status());
  RETURN_IF_ERROR(syscalls::stat(At("dir/file")).status());
  return syscalls::statfs(kMnt).status();
}

absl::Status UseXattrs() {
  std::string file = At("dir/file");
  constexpr size_t kRoom = 64;
  std::array<char, kRoom> buf{};
  RETURN_IF_ERROR(BackingSetxattr(file, "user.x", BlobOf("v"), 0));
  RETURN_IF_ERROR(
      BackingGetxattr(file, "user.x", buf.data(), buf.size()).status());
  RETURN_IF_ERROR(BackingListxattr(file, buf.data(), buf.size()).status());
  return BackingRemovexattr(file, "user.x");
}

// The operations on an open file or directory.
absl::Status UseHandles() {
  constexpr off_t kLength = 8192;
  constexpr size_t kBytes = 4;
  std::array<char, kBytes> buf{};
  int flags = 0;
  ASSIGN_OR_RETURN(FileDescriptor file, syscalls::open(At("dir/file"), O_RDWR));
  RETURN_IF_ERROR(BackingPread(file, buf.data(), buf.size(), 0).status());
  RETURN_IF_ERROR(BackingPwrite(file, buf.data(), buf.size(), 0).status());
  RETURN_IF_ERROR(BackingFallocate(file, 0, 0, kLength));
  RETURN_IF_ERROR(BackingFtruncate(file, kLength / 2));
  // Its last definition is in the stdio.h that gmock.h includes.
  // NOLINTNEXTLINE(misc-include-cleaner)
  RETURN_IF_ERROR(BackingLseek(file, 0, SEEK_HOLE).status());
  RETURN_IF_ERROR(BackingFsync(file));
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETFLAGS>(file, &flags).status());
  ASSIGN_OR_RETURN(FileDescriptor copy,
                   syscalls::open(At("dir/copy"), O_RDWR | O_CREAT, kMode));
  RETURN_IF_ERROR(
      BackingCopyFileRange(file, 0, copy, 0, buf.size(), 0).status());
  ASSIGN_OR_RETURN(FileDescriptor dir,
                   syscalls::open(At("dir"), O_RDONLY | O_DIRECTORY));
  RETURN_IF_ERROR(BackingFsync(dir));
  ASSIGN_OR_RETURN(FileDescriptor unnamed,
                   syscalls::open(At("dir"), O_TMPFILE | O_RDWR, kMode));
  return BackingLinkat(unnamed, "", DirFd::kCwd, At("dir/named"),
                       AT_EMPTY_PATH);
}

TEST(CountersMoveTest, EveryCounterOfADaemonMoves) {
  std::string src = absl::StrCat(TestTmp(), "/src");
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(kMnt), IsOk());
  ASSERT_THAT(Mkdir("/tmp/cache"), IsOk());
  ASSERT_THAT(CountInto(std::string(kCounters)), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount({.source = src,
                                       .mountpoint = std::string(kMnt),
                                       .cache_db = "/tmp/cache/db"}));
  ASSERT_OK_AND_ASSIGN(pid_t pid, mount->Running());
  DaemonCounters daemon = {.counters = std::string(kCounters),
                           .mount = std::string(kMnt),
                           .pid = pid};
  absl::btree_set<std::string> moved;
  ASSERT_THAT(UseNames(), IsOk());
  ASSERT_THAT(UseXattrs(), IsOk());
  ASSERT_THAT(UseHandles(), IsOk());
  ASSERT_THAT(WaitForReleases(daemon), IsOk());
  ASSERT_THAT(StillZero(moved), IsOk());
  // The kernel forgets what it knows of the mount: one inode by an unlink,
  // read before another is queued, and the rest together: queued while the
  // daemon is stopped, for one that keeps up reads each by itself
  // (fs/fuse/dev.c:fuse_read_forget, Linux v6.18.68).
  ASSERT_THAT(syscalls::unlink(At("dir/file")), IsOk());
  ASSERT_THAT(QueuedForgetsRead(daemon), IsOk());
  ASSERT_THAT(mount->Stop(), IsOk());
  absl::Status dropped = DropKernelCaches();
  ASSERT_THAT(mount->Continue(), IsOk());
  ASSERT_THAT(dropped, IsOk());
  ASSERT_THAT(WaitForForgets(daemon), IsOk());
  ASSERT_OK_AND_ASSIGN(absl::btree_set<std::string> zero, StillZero(moved));
  EXPECT_THAT(zero, UnorderedElementsAreArray(StillNames()));
  EXPECT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
