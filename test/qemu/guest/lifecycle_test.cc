// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The start and the stop of dcfs in the foreground: what it refuses to start
// on, what a SIGTERM leaves, a mount over its own source, a second start on a
// cache database, and the one thread it serves with. Its run is traced too
// (trace_lifecycle_test).
#include <sys/types.h>

#include <memory>
// include-cleaner looks for setenv in <stdlib.h>, not <cstdlib>.
#include <stdlib.h>  // NOLINT(modernize-deprecated-headers)

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/mount_programs.h"
#include "test/qemu/guest/tree_listing.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::AnyOf;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::ResultOf;
using ::testing::SizeIs;

constexpr std::string_view kMnt = "/mnt";

// That dcfs did not start, said `why` and did not exit with 0.
auto RefusedWith(const ::testing::Matcher<std::string> &why) {
  return ResultOf(
      "the refusal",
      [](const absl::StatusOr<std::unique_ptr<DaemonMount>> &start) {
        return start.ok() ? std::string("it started")
                          : absl::StrCat("refused: ", start.status());
      },
      AllOf(why, Not(HasSubstr("exited with status 0 "))));
}

class LifecycleTest : public ::testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_THAT(Mkdir(absl::StrCat(TestTmp(), "/d1")), IsOk());
    ASSERT_THAT(Mkdir(absl::StrCat(TestTmp(), "/d1/d2")), IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(TestTmp(), "/d1/d2/deep"), "deep\n"),
                IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(TestTmp(), "/file"), kContent), IsOk());
    ASSERT_THAT(
        BackingSymlinkat("file", DirFd::kCwd, absl::StrCat(TestTmp(), "/link")),
        IsOk());
  }

  // Each test has a cache database of its own.
  absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> Start(
      const std::string &source, std::string_view mountpoint = kMnt,
      std::vector<std::string> flags = {}) const {
    return StartDcfsMount({.source = source,
                           .mountpoint = std::string(mountpoint),
                           .cache_db = cache_db_,
                           .flags = std::move(flags)});
  }

  // The source is the root of a mount.
  std::string source_ = TestTmp();
  std::string cache_db_ = absl::StrCat(
      "/cache/",
      ::testing::UnitTest::GetInstance()->current_test_info()->name(), ".db");
  static constexpr std::string_view kContent = "content\n";
};

TEST_F(LifecycleTest, WithoutArgumentsItSaysHowItIsUsed) {
  EXPECT_THAT(RunAs(kDcfsBinary, {"mount.dcfs"}),
              Exits(Gt(0), HasSubstr("usage: mount.dcfs SOURCE MOUNTPOINT")));
}

TEST_F(LifecycleTest, ASourceThatIsNoDirectoryIsRefused) {
  std::string file = "/tmp/regular-file";
  ASSERT_THAT(WriteFile(file, "not a directory\n"), IsOk());
  for (const std::string &source : {std::string("/nonexistent"), file}) {
    EXPECT_THAT(Start(source),
                RefusedWith(HasSubstr(absl::StrCat("SOURCE ", source))));
    EXPECT_THAT(MountsAt(kMnt), IsOkAndHolds(IsEmpty())) << source;
  }
}

TEST_F(LifecycleTest, AnUnknownOptionIsAUsageError) {
  EXPECT_THAT(Start(source_, kMnt, {"fuse_opt=suid"}),
              RefusedWith(AllOf(HasSubstr("Unknown option fuse_opt=suid"),
                                HasSubstr("exited with status 1 "))));
  EXPECT_THAT(MountsAt(kMnt), IsOkAndHolds(IsEmpty()));
}

// A cache database belongs to one directory of one filesystem.
TEST_F(LifecycleTest, ACacheOfAnotherSourceIsRefused) {
  std::string elsewhere = "/tmp/other";
  std::string beside = absl::StrCat(source_, "/d1");
  ASSERT_THAT(Mkdir(elsewhere), IsOk());
  ASSERT_OK_AND_ASSIGN(auto mount, Start(source_));
  ASSERT_THAT(Listing(kMnt), IsOk());
  ASSERT_THAT(StopDcfsMount(*mount, kMnt), IsOk());

  EXPECT_THAT(Start(elsewhere),
              RefusedWith(HasSubstr("created for filesystem")));
  EXPECT_THAT(MountsAt(kMnt), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(Start(beside),
              RefusedWith(HasSubstr("different source directory")));
  EXPECT_THAT(MountsAt(kMnt), IsOkAndHolds(IsEmpty()));
}

// StopDcfsMount requires the exit status 0 and unmounts what is left.
TEST_F(LifecycleTest, ASigtermLeavesNoWriteAheadLog) {
  ASSERT_OK_AND_ASSIGN(auto mount, Start(source_));
  ASSERT_THAT(StopDcfsMount(*mount, kMnt), IsOk());
  EXPECT_THAT(MountsAt(kMnt), IsOkAndHolds(IsEmpty()));
  std::string log = absl::StrCat(cache_db_, "-wal");
  EXPECT_THAT(FileSize(log),
              AnyOf(IsOkAndHolds(0), StatusIs(absl::StatusCode::kNotFound)));
  // The default threshold is WARNING.
  EXPECT_THAT(mount->Log(),
              IsOkAndHolds(AllOf(Not(HasSubstr("starting: source=")),
                                 Not(HasSubstr("shutdown: clean")))));
}

TEST_F(LifecycleTest, TheStartAndTheStopAreLoggedAtInfo) {
  ASSERT_OK_AND_ASSIGN(auto mount, Start(source_, kMnt, {"stderrthreshold=0"}));
  ASSERT_THAT(StopDcfsMount(*mount, kMnt), IsOk());
  EXPECT_THAT(
      mount->Log(),
      IsOkAndHolds(AllOf(HasSubstr(absl::StrCat("starting: source=", source_,
                                                " cache_db=", cache_db_,
                                                " mountpoint=", kMnt)),
                         HasSubstr("shutdown: clean"))));
}

TEST_F(LifecycleTest, ItMountsOverItsOwnSource) {
  std::string file = absl::StrCat(source_, "/file");
  ASSERT_THAT(MountsAt(source_), IsOkAndHolds(SizeIs(1)));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> listing, Listing(source_));
  ASSERT_OK_AND_ASSIGN(auto over, Start(source_, source_));
  EXPECT_THAT(MountsAt(source_), IsOkAndHolds(SizeIs(2)));
  EXPECT_THAT(Listing(source_), IsOkAndHolds(listing));
  EXPECT_THAT(ReadFileToString(file), IsOkAndHolds(kContent));
  ASSERT_THAT(StopDcfsMount(*over, source_), IsOk());
  EXPECT_THAT(MountsAt(source_), IsOkAndHolds(SizeIs(1)));
  EXPECT_THAT(ReadFileToString(file), IsOkAndHolds(kContent));

  // The same cache serves the source at another mountpoint.
  ASSERT_OK_AND_ASSIGN(auto beside, Start(source_));
  EXPECT_THAT(Listing(kMnt), IsOkAndHolds(listing));
  EXPECT_THAT(StopDcfsMount(*beside, kMnt), IsOk());
}

// libfuse serves with a thread for each CPU, over io_uring, if the kernel
// offers it and the environment asks for it. dcfs is written for one thread.
TEST_F(LifecycleTest, ItServesWithOneThreadThoughIoUringIsOffered) {
  constexpr std::string_view kOffer =
      "/sys/module/fuse/parameters/enable_uring";
  ASSERT_THAT(WriteFile(kOffer, "Y"), IsOk());
  // NOLINTBEGIN(concurrency-mt-unsafe): this test is single-threaded
  ASSERT_EQ(::setenv("FUSE_URING_ENABLE", "1", 1), 0);
  auto started = Start(source_);
  ASSERT_EQ(::unsetenv("FUSE_URING_ENABLE"), 0);
  // NOLINTEND(concurrency-mt-unsafe)
  ASSERT_OK_AND_ASSIGN(auto mount, std::move(started));
  EXPECT_THAT(Listing(kMnt), IsOk());
  ASSERT_OK_AND_ASSIGN(pid_t pid, mount->Running());
  EXPECT_THAT(ListDirectory(absl::StrCat("/proc/", pid, "/task")),
              IsOkAndHolds(SizeIs(1)));
  EXPECT_THAT(StopDcfsMount(*mount, kMnt), IsOk());
  EXPECT_THAT(WriteFile(kOffer, "N"), IsOk());
}

TEST_F(LifecycleTest, ACacheInUseIsRefusedUntilItsDaemonIsGone) {
  std::string second = "/tmp/mnt2";
  ASSERT_THAT(Mkdir(second), IsOk());
  ASSERT_OK_AND_ASSIGN(auto mount, Start(source_));
  EXPECT_THAT(Start(source_, second), RefusedWith(HasSubstr("in use")));
  EXPECT_THAT(MountsAt(second), IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(StopDcfsMount(*mount, kMnt), IsOk());
  ASSERT_OK_AND_ASSIGN(auto next, Start(source_));
  EXPECT_THAT(StopDcfsMount(*next, kMnt), IsOk());
}

}  // namespace
}  // namespace dcfs
