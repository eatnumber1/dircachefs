// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The FUSE requests that the kernel sends dcfs for one operation of a user,
// each with the kernel's caches cold and dcfs's warm. They are exact: a count
// that rises is a cost to explain in the commit that changes it here, and one
// that falls is taken over.
//
// Counts are judged in the plain build only (test/qemu/README.md, "Budgets").
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/environment.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_release.h"
#include "test/qemu/guest/reclaim.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ContainerEq;

constexpr std::string_view kMnt = "/mnt";
// What MakeTree makes, its root included.
constexpr int kTreeDirectories = 13;
constexpr std::string_view kDeep = "/d1/d2/d3/d4/d5/d6/d7/d8/d9/d10";
constexpr int kDeepComponents = 11;

absl::Status MakeFiles(const std::string &directory, int count) {
  RETURN_IF_ERROR(Mkdir(directory));
  for (int i = 0; i < count; ++i) {
    RETURN_IF_ERROR(WriteFile(absl::StrCat(directory, "/f", i), "x\n"));
  }
  return absl::OkStatus();
}

// Directories three deep, the lowest with files.
absl::Status MakeTree(const std::string &root) {
  constexpr int kFanOut = 3;
  constexpr int kFiles = 5;
  RETURN_IF_ERROR(Mkdir(root));
  for (int i = 0; i < kFanOut; ++i) {
    std::string directory = absl::StrCat(root, "/d", i);
    RETURN_IF_ERROR(Mkdir(directory));
    for (int j = 0; j < kFanOut; ++j) {
      RETURN_IF_ERROR(MakeFiles(absl::StrCat(directory, "/e", j), kFiles));
    }
  }
  return absl::OkStatus();
}

// Whether this build is the one that counts are judged in.
absl::StatusOr<bool> CountsAreJudged() {
  ASSIGN_OR_RETURN(auto environment, ReadEnvironment());
  return kDaemonCounts && !environment.contains("DCFS_COVERAGE");
}

class RequestCountsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(CountInto(daemon_.counters), IsOk());
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(MakeFiles(absl::StrCat(source_, "/ls"), 100), IsOk());
    ASSERT_THAT(MakeTree(absl::StrCat(source_, "/t")), IsOk());
    ASSERT_THAT(RunCommand({"/bin/mkdir", "-p", absl::StrCat(source_, kDeep)}),
                IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(source_, kDeep, "/f"), "x\n"), IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(source_, "/cat.txt"), "contents\n"),
                IsOk());
    ASSERT_OK_AND_ASSIGN(
        mount_, DcfsMount::Start({.source = source_,
                                  .mountpoint = std::string(kMnt),
                                  .cache_db = absl::StrCat("/cache/", name_)}));
    ASSERT_OK_AND_ASSIGN(daemon_.pid, mount_->Running());
    ASSERT_THAT(ListTree(kMnt).status(), IsOk());
    ASSERT_THAT(ReadFileToString(absl::StrCat(kMnt, "/cat.txt")).status(),
                IsOk());
  }

  void TearDown() override {
    EXPECT_THAT(NothingReclaimed(), IsOk());
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  // The requests of `command`, its RELEASEs too, with the kernel's caches
  // dropped before it.
  absl::StatusOr<Costs> RequestsOf(const std::vector<std::string> &command) {
    RETURN_IF_ERROR(DropCachesQuiesced(source_));
    RETURN_IF_ERROR(WaitForForgets(daemon_));
    ASSIGN_OR_RETURN(Costs costs, CostsOf(daemon_, [&]() -> absl::Status {
                       RETURN_IF_ERROR(RunCommand(command));
                       return WaitForReleases(daemon_);
                     }));
    costs.erase(std::string(kBackingCalls));
    return costs;
  }

  // `command` works and, in the build that counts are judged in, costs
  // `requests`.
  void ExpectRequests(const std::vector<std::string> &command,
                      const Costs &requests) {
    ASSERT_OK_AND_ASSIGN(bool judged, CountsAreJudged());
    ASSERT_OK_AND_ASSIGN(Costs costs, RequestsOf(command));
    if (judged) EXPECT_THAT(costs, ContainerEq(requests));
  }

  std::string name_ =
      ::testing::UnitTest::GetInstance()->current_test_info()->name();
  std::string source_ = absl::StrCat(TestTmp(), "/", name_);
  DaemonCounters daemon_ = {.counters = absl::StrCat("/tmp/", name_),
                            .mount = std::string(kMnt)};
  std::unique_ptr<DcfsMount> absl_nullable mount_;
};

// One lookup, of the directory: the entries come with their attributes. Linux
// asks for as many entries as the caller's buffer holds since v6.16, and for
// one page of them before (fs/fuse/readdir.c, fuse_readdir_uncached). The last
// READDIRPLUS finds the end.
TEST_F(RequestCountsTest, LsOfAHundredFiles) {
  constexpr int kByTheBuffer = 2;
  constexpr int kByThePage = 6;
  ASSERT_OK_AND_ASSIGN(bool fills_the_buffer, KernelIsAtLeast(6, 16));
  ExpectRequests(
      {"/bin/ls", "-l", absl::StrCat(kMnt, "/ls")},
      {{"request.LOOKUP", 1},
       {"request.OPENDIR", 1},
       {"request.READDIRPLUS", fills_the_buffer ? kByTheBuffer : kByThePage},
       {"request.RELEASEDIR", 1}});
}

// Two READDIRPLUS of each directory: the entries, then the end.
TEST_F(RequestCountsTest, FindOverATree) {
  ExpectRequests({"/bin/find", absl::StrCat(kMnt, "/t")},
                 {{"request.LOOKUP", 1},
                  {"request.OPENDIR", kTreeDirectories},
                  {"request.READDIRPLUS", 2 * kTreeDirectories},
                  {"request.RELEASEDIR", kTreeDirectories}});
}

// A lookup of each component, the file too.
TEST_F(RequestCountsTest, StatOfADeepPath) {
  ExpectRequests({"/bin/stat", absl::StrCat(kMnt, kDeep, "/f")},
                 {{"request.LOOKUP", kDeepComponents}});
}

// No READ: the kernel reads the backing file itself, by passthrough.
TEST_F(RequestCountsTest, CatOfAFile) {
  ExpectRequests({"/bin/cat", absl::StrCat(kMnt, "/cat.txt")},
                 {{"request.FLUSH", 1},
                  {"request.LOOKUP", 1},
                  {"request.OPEN", 1},
                  {"request.RELEASE", 1}});
}

}  // namespace
}  // namespace dcfs
