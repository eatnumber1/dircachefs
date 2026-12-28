// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// File contents served by FUSE passthrough: they are the backing file's, the
// kernel reads them without dcfs, and opens of either kind leave no descriptor
// in the daemon. Metadata comes from dcfs's cache. (Writes: guest/write.sh.)
// The comments name the checks of the shell script this replaced.
#include <fcntl.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/daemon_descriptors.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Field;
using ::testing::Ge;
using ::testing::Gt;
using ::testing::Lt;
using ::testing::SizeIs;

constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kBig = "/mnt/big.bin";
constexpr std::string_view kSmall = "/mnt/small.txt";
constexpr std::string_view kSmallText = "dcfs passthrough test file";
// chosen: many times the mount's largest read, 1 MiB.
constexpr size_t kMebibyte = size_t{1} << 20U;
constexpr size_t kBigBytes = 64 * kMebibyte;
// Without passthrough, reading the big file is at least kBigBytes / 1 MiB READs
// of the daemon; with it, none.
constexpr int64_t kReadsWithoutPassthrough = 64;
// The block layer's own limit of one request
// (include/linux/blkdev.h:BLK_DEF_MAX_SECTORS_CAP), at most 4 MiB.
constexpr size_t kLargestDiskRead = 4 * kMebibyte;
constexpr size_t kTreeFiles = 200;

// Reads the file at `path` to its end, 1 MiB at a time; its size.
absl::StatusOr<size_t> ReadThrough(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  std::vector<char> buffer(kMebibyte);
  size_t total = 0;
  while (true) {
    ASSIGN_OR_RETURN(size_t n, BackingRead(file, buffer.data(), buffer.size()));
    if (n == 0) return total;
    total += n;
  }
}

// The read requests that `fn` makes of the backing disk.
absl::StatusOr<uint64_t> DiskReadsOf(absl::FunctionRef<absl::Status()> fn) {
  ASSIGN_OR_RETURN(uint64_t before, CostCgroupReadRequests("vdb"));
  RETURN_IF_ERROR(fn());
  ASSIGN_OR_RETURN(uint64_t after, CostCgroupReadRequests("vdb"));
  return after - before;
}

class PassthroughTest : public ::testing::Test {
 protected:
  // The disk has no room for a big file of each test's own: they link this one.
  static void SetUpTestSuite() {
    std::vector<std::string> argv = {"testutil", "seedfile", BigFile(),
                                     absl::StrCat(kBigBytes), "3"};
    ASSERT_THAT(RunProgram("/test/data/testutil", argv, Capture::kOutput),
                IsOkAndHolds(Field(&ProgramRun::wait_status, 0)));
  }

  static std::string BigFile() { return absl::StrCat(TestTmp(), "/big"); }

  void SetUp() override {
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(source_, "/small.txt"), kSmallText),
                IsOk());
    ASSERT_THAT(BackingLinkat(DirFd::kCwd, BigFile(), DirFd::kCwd,
                              absl::StrCat(source_, "/big.bin"), 0),
                IsOk());
    // Files three levels deep.
    std::array directories = {absl::StrCat(source_, "/tree"),
                              absl::StrCat(source_, "/tree/d1"),
                              absl::StrCat(source_, "/tree/d1/d2")};
    for (const std::string &directory : directories) {
      ASSERT_THAT(Mkdir(directory), IsOk());
    }
    for (size_t i = 0; i < kTreeFiles; ++i) {
      ASSERT_THAT(WriteFile(absl::StrCat(directories.at(i % directories.size()),
                                         "/file_", i, ".txt"),
                            absl::StrCat("tree content ", i, "\n")),
                  IsOk());
    }
    ASSERT_THAT(Start(), IsOk());
  }

  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  // mount, restart-mount.
  absl::Status Start() {
    RETURN_IF_ERROR(CountInto(daemon_.counters));
    ASSIGN_OR_RETURN(
        mount_, StartDcfsMount({.source = source_,
                                .mountpoint = std::string(kMnt),
                                .cache_db = absl::StrCat("/cache/", name_)}));
    ASSIGN_OR_RETURN(daemon_.pid, mount_->Running());
    return absl::OkStatus();
  }

  std::string name_ =
      ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::string source_ = absl::StrCat(TestTmp(), "/", name_);
  DaemonCounters daemon_ = {.counters = absl::StrCat("/tmp/", name_),
                            .mount = std::string(kMnt)};
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

// cat-matches, md5-matches; restart, with the same cache.
TEST_F(PassthroughTest, ContentsAreTheBackingFilesAlsoAfterARestart) {
  EXPECT_THAT(ReadFileToString(kSmall), IsOkAndHolds(kSmallText));
  EXPECT_THAT(CompareTrees(source_, kMnt), IsOk());
  ASSERT_THAT(mount_->Unmount(), IsOk());
  ASSERT_THAT(Start(), IsOk());
  EXPECT_THAT(ReadFileToString(kSmall), IsOkAndHolds(kSmallText));
}

// metadata-still-zero, content-read-hits-disk: that a content read is seen
// shows that the counter would see a metadata read.
TEST_F(PassthroughTest, OnlyContentsAreReadFromTheDisk) {
  ASSERT_THAT(ListTree(kMnt), IsOk());
  ASSERT_THAT(DropCachesQuiesced(source_), IsOk());
  ASSERT_THAT(WaitForForgets(daemon_), IsOk());
  EXPECT_THAT(DiskReadsOf([] { return ListTree(kMnt).status(); }),
              IsOkAndHolds(0));
  EXPECT_THAT(DiskReadsOf([] { return ReadThrough(kBig).status(); }),
              IsOkAndHolds(Ge(kBigBytes / kLargestDiskRead)));
}

// passthrough-active. The READs that the daemon answered are counted, which
// neither the host's load nor the accelerator moves.
TEST_F(PassthroughTest, TheKernelReadsTheContentsWithoutDcfs) {
  ASSERT_THAT(DropCaches(source_), IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t before, Counter(daemon_, "request.READ"));
  EXPECT_THAT(ReadThrough(kBig), IsOkAndHolds(kBigBytes));
  EXPECT_THAT(Counter(daemon_, "request.READ"),
              IsOkAndHolds(Lt(before + (kReadsWithoutPassthrough / 2))))
      << "passthrough off?";
}

// write-open-succeeds.
TEST_F(PassthroughTest, AFileOpenedForWritingReachesTheBackingFile) {
  ASSERT_THAT(WriteFile(kSmall, "x\n"), IsOk());
  EXPECT_THAT(ReadFileToString(absl::StrCat(source_, "/small.txt")),
              IsOkAndHolds("x\n"));
}

// open-many.
TEST_F(PassthroughTest, FilesReadAndClosedLeaveNoDescriptor) {
  ASSERT_THAT(ListTree(kMnt), IsOk());
  ASSERT_THAT(WaitForReleases(daemon_), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before,
                       OpenDescriptors(daemon_));
  ASSERT_THAT(Snapshot("/mnt/tree"), IsOkAndHolds(SizeIs(Gt(kTreeFiles))));
  ASSERT_THAT(WaitForReleases(daemon_), IsOk());
  EXPECT_THAT(OpenDescriptors(daemon_), IsOkAndHolds(SizeIs(before.size())))
      << "before the reads: " << ::testing::PrintToString(before);
}

}  // namespace
}  // namespace dcfs
