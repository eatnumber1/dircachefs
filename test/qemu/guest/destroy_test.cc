// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a shutdown costs. At an unmount the kernel sends no FORGET, so DESTROY
// reconciles each file written in the run that the kernel still caches
// (docs/design.md, "mmap after close"): it asks whether an open file of it is
// left, then makes one statx, both through the descriptor that dcfs holds on
// the file, which reads no disk. The comments name the checks of the shell
// script this replaced.
#include <fcntl.h>
#include <sys/resource.h>

#include <csignal>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/daemon_descriptors.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/reclaim.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::SizeIs;

// The claims hold at any number of files, and 20,000 took an executor's
// emulator 1007 to 1760 s (russ, 2026-12-14, chose "Lower to 2000 remote").
constexpr size_t kDirectories = 20;
constexpr size_t kFilesOfEach = 100;
constexpr size_t kFiles = kDirectories * kFilesOfEach;
constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kCounters = "/tmp/counters";

// Writes the files through dcfs, and keeps the inode of each in the kernel.
absl::StatusOr<std::vector<FileDescriptor>> WriteAndHoldFiles() {
  std::vector<FileDescriptor> held;
  held.reserve(kFiles);
  for (size_t i = 0; i < kDirectories; ++i) {
    std::string directory = absl::StrCat(kMnt, "/d", i);
    RETURN_IF_ERROR(Mkdir(directory));
    for (size_t j = 0; j < kFilesOfEach; ++j) {
      std::string path = absl::StrCat(directory, "/f", j);
      RETURN_IF_ERROR(WriteFile(path, path));
      ASSIGN_OR_RETURN(FileDescriptor file,
                       BackingOpenat(DirFd::kCwd, path, O_PATH));
      held.push_back(std::move(file));
    }
  }
  return held;
}

TEST(DestroyTest, AShutdownAsksTwiceOfEachWrittenFileAndReadsNothing) {
  constexpr rlim_t kDescriptors = 2 * kFiles;
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, {.rlim_cur = kDescriptors,
                                                  .rlim_max = kDescriptors}),
              IsOk());
  // No sync point of dcfs's own is among the calls.
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  ASSERT_THAT(CountInto(std::string(kCounters)), IsOk());
  MountSpec spec = {.source = absl::StrCat(TestTmp(), "/src"),
                    .mountpoint = std::string(kMnt),
                    .cache_db = "/cache/dcfs.db"};
  ASSERT_THAT(Mkdir(spec.source), IsOk());
  std::string unread = absl::StrCat(TestTmp(), "/unread");
  ASSERT_THAT(WriteFile(unread, std::string(size_t{1} << 16U, 'x')), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(pid_t pid, mount->Running());
  DaemonCounters daemon = {.counters = std::string(kCounters),
                           .mount = std::string(kMnt),
                           .pid = pid};

  // mktree, held-descriptors, hold-tree.
  ASSERT_OK_AND_ASSIGN(std::vector<FileDescriptor> held, WriteAndHoldFiles());
  ASSERT_THAT(WaitForReleases(daemon), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before,
                       OpenDescriptors(daemon));
  EXPECT_THAT(before, SizeIs(Gt(kFiles)));

  // still-held: with the caches dropped, only dcfs's descriptors keep the
  // backing filesystem's inodes in memory. Each file and its directory is
  // still known to the kernel.
  ASSERT_THAT(DropCachesQuiesced(spec.source), IsOk());
  ASSERT_THAT(QueuedForgetsRead(daemon), IsOk());
  EXPECT_THAT(LookupNodes(daemon), IsOkAndHolds(kFiles + kDirectories));
  EXPECT_THAT(OpenDescriptors(daemon), IsOkAndHolds(SizeIs(before.size())));

  ASSERT_OK_AND_ASSIGN(int64_t calls, Counter(daemon, kBackingCalls));
  ASSERT_OK_AND_ASSIGN(uint64_t reads, CostCgroupReadRequests("vdb"));
  ASSERT_THAT(syscalls::kill(pid, SIGTERM), IsOk());
  // clean-exit, shutdown-reads-nothing.
  EXPECT_THAT(mount->Reap(), IsOkAndHolds(0));
  EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(reads));
  // shutdown-reconciles-each-file-once.
  ASSERT_OK_AND_ASSIGN(std::string counters, ReadFileToString(kCounters));
  ASSERT_OK_AND_ASSIGN(Costs costs, CostsIn(counters));
  EXPECT_EQ(costs[std::string(kBackingCalls)],
            static_cast<uint64_t>(calls) + (2 * kFiles));
  // The counter sees a read.
  ASSERT_THAT(ReadFileToString(unread), IsOk());
  EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(Gt(reads)));
  // no-reclaim: memory that the kernel took back would have cost dcfs some of
  // its descriptors.
  EXPECT_THAT(NothingReclaimed(), IsOk());

  // recorded-clean.
  held.clear();
  ASSERT_THAT(BackingUmount2(kMnt, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(mount, StartDcfsMount(spec));
  EXPECT_THAT(mount->Log(),
              IsOkAndHolds(Not(HasSubstr("did not shut down cleanly"))));
  EXPECT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
