// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A written file's last close and last FORGET leak no descriptor (the backing
// file, its passthrough registration, the O_PATH one held until the FORGET)
// when the writes they make to the cache database fail. They fail because the
// cache's disk is full meanwhile. The release's own read of the attributes
// cannot be made to fail from here: dir_cache_fs_open_test.cc's
// AFailedReadAtTheLastWritableReleaseLeaksNothing has that case.
// The comments name the checks of the shell script this replaced.
#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (the mount's flags)

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/daemon_descriptors.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/fill_filesystem.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/reclaim.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ContainsRegex;
using ::testing::Gt;
using ::testing::SizeIs;

constexpr std::string_view kFill = "/cache/fill";
constexpr std::string_view kCache = "/cache/dcfs.db";
constexpr std::string_view kCounters = "/tmp/counters";
constexpr std::string_view kFile = "/mnt/leak-test";
constexpr std::string_view kContents = "sixteen bytes...";

TEST(ReleaseLeakTest, AFailedRecordOfAWrittenFileLeaksNoDescriptor) {
  std::string source = absl::StrCat(TestTmp(), "/src");
  ASSERT_THAT(Mkdir(source), IsOk());
  ASSERT_THAT(BackingMount("tmpfs", "/cache", "tmpfs", 0, "size=16m"), IsOk());
  // No sync point of dcfs's own comes while the disk is full.
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  ASSERT_THAT(CountInto(std::string(kCounters)), IsOk());
  // mount.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount({.source = source,
                                       .mountpoint = "/mnt",
                                       .cache_db = std::string(kCache)}));
  ASSERT_OK_AND_ASSIGN(pid_t pid, mount->Running());
  DaemonCounters daemon = {
      .counters = std::string(kCounters), .mount = "/mnt", .pid = pid};
  // Answered only once the daemon's loop runs: the count is the steady state's.
  ASSERT_THAT(ListDirectory("/mnt"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before,
                       OpenDescriptors(daemon));

  // writehold-ready, open-allocates-fd.
  {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor file,
        BackingOpenat(DirFd::kCwd, kFile, O_WRONLY | O_CREAT | O_EXCL, 0644));
    ASSERT_THAT(BackingWrite(file, kContents.data(), kContents.size()),
                IsOkAndHolds(kContents.size()));
    EXPECT_THAT(OpenDescriptors(daemon),
                IsOkAndHolds(SizeIs(Gt(before.size()))));

    ASSERT_THAT(FillFilesystem(std::string(kFill)), IsOk());

    // The last close, then the last FORGET, with the disk full. The dentry LRU
    // gives a name a second chance, so the caches are dropped twice. Nothing
    // holds an inode of the mount now, so the kernel forgets every one.
    file = FileDescriptor();
    ASSERT_THAT(DropKernelCaches(), IsOk());
    ASSERT_THAT(DropKernelCaches(), IsOk());
    ASSERT_THAT(WaitForForgets(daemon), IsOk());
    RemoveAll(kFill);
  }

  // forget-record-failed-as-forced. The checking daemon counts a request at its
  // end, so the line is in the log by now.
  EXPECT_THAT(
      mount->Log(),
      IsOkAndHolds(ContainsRegex(
          "could not (record|begin reconciling) the attributes of [^\n]*"
          "written inode[^\n]*leaving them")))
      << "no write of the FORGET failed: the cache found space";
  // no-fd-leak.
  EXPECT_THAT(OpenDescriptors(daemon), IsOkAndHolds(SizeIs(before.size())))
      << "before the open: " << ::testing::PrintToString(before);
  // daemon-still-alive.
  EXPECT_THAT(mount->Alive(), IsOk());
  // attrs-repopulate-after-forced-failure.
  EXPECT_THAT(FileSize(kFile), IsOkAndHolds(kContents.size()));
  EXPECT_THAT(mount->Unmount(), IsOk());

  // no-reclaim: the FORGETs were the test's own, not those of a kernel short of
  // memory.
  EXPECT_THAT(NothingReclaimed(), IsOk());
}

}  // namespace
}  // namespace dcfs
