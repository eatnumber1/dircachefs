// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Request cancellation (docs/design.md, "Cancellation"). The first listing of
// a large directory through dcfs is one request of many reads. The kernel waits
// for dcfs's reply even for a caller that SIGKILL ended, so without
// interruption points an interrupted `ls` waits for all of them.
//
// How far a listing got is counted in reads of the slow disk, not timed. The
// counts are printed as TT-LOG lines too, which uml_runner holds to
// guest/cancel.expected (test/qemu/README.md, "Expected numbers").
// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers)
#include <signal.h>
#include <sys/wait.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/reclaim.h"
#include "test/qemu/guest/slow_backing.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::ContainsRegex;
using ::testing::HasSubstr;
using ::testing::Lt;
using ::testing::Not;
using ::testing::SizeIs;

constexpr std::string_view kDisk = "/dev/vdb";
constexpr std::string_view kSource = "/tmp/src";
constexpr std::string_view kMnt = "/mnt";
constexpr int kDelayMs = 10;  // chosen: a seek of a spinning disk
constexpr int kBig = 20000;
constexpr int kSmallTree = 200;

// What `ls` prints of `directory`, sorted: a program's listing, since the
// requests of one are what guest/cancel.expected counts.
absl::StatusOr<std::vector<std::string>> Listing(std::string_view directory) {
  std::vector<std::string> command = {"/bin/ls", std::string(directory)};
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(command.front(), command, Capture::kStdout));
  if (run.wait_status != 0) {
    return FailedPreconditionErrorBuilder()
           << "ls " << directory << ": " << DescribeWaitStatus(run.wait_status);
  }
  std::vector<std::string> names =
      absl::StrSplit(run.output, '\n', absl::SkipEmpty());
  absl::c_sort(names);
  return names;
}

void Log(std::string_view step, uint64_t reads) {
  absl::PrintF("TT-LOG cancel %s %d\n", step, reads);
}

absl::Status MakeTrees() {
  RETURN_IF_ERROR(MakeBenchmarkTree(kSource, kSmallTree, kBig));
  std::string other = absl::StrCat(kSource, "/k");
  RETURN_IF_ERROR(Mkdir(other));
  return MakeBenchmarkTree(other, 1, kBig);
}

class CancelTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(MountSlow(kDisk, kSource, kDelayMs, MakeTrees), IsOk());
    // Only --v=2 logs each request with its reply.
    ASSERT_OK_AND_ASSIGN(
        mount_, StartDcfsMount({.source = std::string(kSource),
                                .mountpoint = std::string(kMnt),
                                .cache_db = absl::StrCat(TestTmp(), "/dcfs.db"),
                                .flags = {"stderrthreshold=0", "v=2"}}));
  }

  void TearDown() override {
    // no-reclaim.
    EXPECT_THAT(NothingReclaimed(), IsOk());
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
    EXPECT_THAT(UnmountSlow(kSource), IsOk());
  }

  // The reads of the slow disk while `command` runs, with every cache cold,
  // until `signal` ends it after 0.1 s. An error if it ends otherwise.
  // chosen: a small part of the time of a whole listing.
  static absl::StatusOr<uint64_t> ReadsUntil(
      int signal, const std::vector<std::string> &command) {
    RETURN_IF_ERROR(DropCaches(kSource));
    ASSIGN_OR_RETURN(uint64_t before, SlowReads());
    std::vector<std::string> argv = {"/bin/timeout", "-s", absl::StrCat(signal),
                                     "0.1"};
    argv.insert(argv.end(), command.begin(), command.end());
    ASSIGN_OR_RETURN(ProgramRun run,
                     RunProgram(argv.front(), argv, Capture::kNothing));
    if (!WIFSIGNALED(run.wait_status) || WTERMSIG(run.wait_status) != signal) {
      return FailedPreconditionErrorBuilder()
             << command.front() << " was not ended by signal " << signal << ": "
             << DescribeWaitStatus(run.wait_status);
    }
    ASSIGN_OR_RETURN(uint64_t after, SlowReads());
    return after - before;
  }

  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

TEST_F(CancelTest, AnInterruptedListingStopsEarlyAndLeavesNothingWrong) {
  std::string big = absl::StrCat(kMnt, "/big");
  // ls-interrupted.
  ASSERT_OK_AND_ASSIGN(uint64_t interrupted,
                       ReadsUntil(SIGINT, {"/bin/ls", big}));
  // never-eintr: as on a local disk no request fails for a signal, the
  // interrupted listing's READDIRPLUS among them. It gives the names that it
  // has.
  EXPECT_THAT(mount_->Log(),
              IsOkAndHolds(AllOf(ContainsRegex("Readdirplus.*OK"),
                                 Not(HasSubstr("Interrupted before")))));
  // stat-after.
  EXPECT_THAT(RunCommand({"/bin/stat", absl::StrCat(kMnt, "/t/000/00/f00")}),
              IsOk());
  // Of another directory: without interruption points the first is listed
  // whole by now, and a listing of it would read nothing.
  ASSERT_OK_AND_ASSIGN(
      uint64_t killed,
      ReadsUntil(SIGKILL, {"/bin/find", absl::StrCat(kMnt, "/k/big")}));

  ASSERT_THAT(DropCaches(kSource), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t before, SlowReads());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> served, Listing(big));
  ASSERT_OK_AND_ASSIGN(uint64_t after, SlowReads());
  uint64_t full = after - before;
  Log("ls-sigint-reads", interrupted);
  Log("find-sigkill-reads", killed);
  Log("full-listing-reads", full);
  // ls-sigint, find-sigkill: with no interruption points they are all of the
  // reads. chosen: under a quarter is a small part.
  constexpr uint64_t kSmallPart = 4;
  EXPECT_THAT(interrupted * kSmallPart, Lt(full));
  EXPECT_THAT(killed * kSmallPart, Lt(full));

  // full-listing.
  EXPECT_THAT(served, SizeIs(kBig));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> backing,
                       Listing(absl::StrCat(kSource, "/big")));
  EXPECT_TRUE(served == backing) << "dcfs lists other names than the backing";
  // cached-listing.
  ASSERT_THAT(DropCaches(kSource), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> cached, Listing(big));
  EXPECT_TRUE(cached == backing) << "dcfs's cache lists other names";
}

}  // namespace
}  // namespace dcfs
