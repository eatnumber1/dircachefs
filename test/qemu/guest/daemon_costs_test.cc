// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// WaitForReleases (daemon_costs.h) ends with an error, with no timer, when
// the daemon ends before it has the release of every handle: here a daemon
// killed while a file it opened stays open, so its RELEASE never comes.
#include "test/qemu/guest/daemon_costs.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Pair;
using ::testing::UnorderedElementsAre;

constexpr std::string_view kTestutil = "/test/data/testutil";

TEST(DaemonCostsTest, WaitForReleasesFailsWhenTheDaemonEnds) {
  std::string src = absl::StrCat(TestTmp(), "/src");
  std::string cached = "/mnt/cached";
  std::string cache_dir = "/tmp/costs-cache";
  std::string counters = "/tmp/costs-counters";
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(cached), IsOk());
  ASSERT_THAT(Mkdir(cache_dir), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(src, "/f"), "data"), IsOk());
  ASSERT_THAT(CountInto(counters), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> mount,
      StartDcfsMount({.source = src,
                      .mountpoint = cached,
                      .cache_db = absl::StrCat(cache_dir, "/db")}));
  ASSERT_OK_AND_ASSIGN(pid_t pid, mount->Running());
  // An OPEN whose RELEASE has not come: the file stays open.
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       syscalls::open(absl::StrCat(cached, "/f"), O_RDONLY));
  // The daemon counts the OPEN after it replies: kill it only once it has.
  ASSERT_THAT(RunCommand({std::string(kTestutil), "waitcount", counters,
                          "ok.OPEN>=1", "--", absl::StrCat(pid)}),
              IsOk());
  ASSERT_THAT(mount->Kill(), IsOk());

  // The daemon may still be exiting, or a zombie not yet reaped: it has
  // ended all the same.
  EXPECT_THAT(
      WaitForReleases({.counters = counters, .mount = cached, .pid = pid}),
      StatusIs(absl::StatusCode::kInternal,
               AllOf(HasSubstr(absl::StrCat("-- ", pid)),
                     HasSubstr("exited with status 1"))));
  EXPECT_THAT(mount->Crash(), IsOk());
}

// A file the caller holds open keeps the kernel's lookup of it, so its FORGET
// never comes: the wait ends with an error when the daemon ends first, as
// WaitForReleases does.
TEST(DaemonCostsTest, WaitForForgetsFailsWhenTheDaemonEnds) {
  std::string src = absl::StrCat(TestTmp(), "/forget-src");
  std::string cached = "/mnt/forget-cached";
  std::string cache_dir = "/tmp/forget-cache";
  std::string counters = "/tmp/forget-counters";
  ASSERT_THAT(Mkdir(src), IsOk());
  ASSERT_THAT(Mkdir(cached), IsOk());
  ASSERT_THAT(Mkdir(cache_dir), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(src, "/f"), "data"), IsOk());
  ASSERT_THAT(CountInto(counters), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> mount,
      StartDcfsMount({.source = src,
                      .mountpoint = cached,
                      .cache_db = absl::StrCat(cache_dir, "/db")}));
  ASSERT_OK_AND_ASSIGN(pid_t pid, mount->Running());
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       syscalls::open(absl::StrCat(cached, "/f"), O_RDONLY));
  ASSERT_THAT(RunCommand({std::string(kTestutil), "waitcount", counters,
                          "ok.OPEN>=1", "--", absl::StrCat(pid)}),
              IsOk());
  ASSERT_THAT(mount->Kill(), IsOk());

  EXPECT_THAT(
      WaitForForgets({.counters = counters, .mount = cached, .pid = pid}),
      StatusIs(absl::StatusCode::kInternal,
               AllOf(HasSubstr(absl::StrCat("-- ", pid)),
                     HasSubstr("exited with status 1"))));
  EXPECT_THAT(mount->Crash(), IsOk());
}

TEST(DaemonCostsTest, CostsInNeedsTheBackingCallsAndTheRequests) {
  EXPECT_THAT(CostsIn("steps 3\nbacking_calls 2\nrequest.LOOKUP 0\n"
                      "request.STATFS 7\nended.LOOKUP 0\n"),
              IsOkAndHolds(UnorderedElementsAre(Pair(kBackingCalls, 2),
                                                Pair("request.LOOKUP", 0))));
  EXPECT_THAT(CostsIn(""), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(CostsIn("request.LOOKUP 1\n"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(CostsIn("backing_calls 1\nrequest.STATFS 1\n"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(CostsIn("backing_calls 1\nrequest.LOOKUP x\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("request.LOOKUP x")));
}

TEST(DaemonCostsTest, ACounterThatIsAbsentIsAnError) {
  constexpr std::string_view kText = "steps 3\nok.OPEN x\n";
  EXPECT_THAT(CounterIn(kText, "steps"), IsOkAndHolds(3));
  EXPECT_THAT(CounterIn(kText, "step"), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(CounterIn(kText, "ok.OPEN"),
              StatusIs(absl::StatusCode::kNotFound));
}

// The kernel's command line names the build, and CountsAreJudged does not read
// it: a function that answered false in the plain build too would leave every
// count of every test unheld.
TEST(DaemonCostsTest, CountsAreJudgedInThePlainBuildOnly) {
  ASSERT_OK_AND_ASSIGN(std::string cmdline, ReadFileToString("/proc/cmdline"));
  bool plain = true;
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    if (word.starts_with("dcfs_cov=") ||
        (absl::ConsumePrefix(&word, "dcfs_sanitizer=") && !word.empty())) {
      plain = false;
    }
  }
  EXPECT_THAT(CountsAreJudged(), IsOkAndHolds(plain)) << cmdline;
}

// An absent counter is not 0, in either reading.
TEST(DaemonCostsTest, DeltaRefusesAKindThatOnlyOneReadingHas) {
  constexpr uint64_t kLater = 3;
  Costs both = {{"request.LOOKUP", 1}, {"request.OPEN", 1}};
  Costs lookups = {{"request.LOOKUP", kLater}};
  EXPECT_THAT(Delta(both, {{"request.LOOKUP", kLater}, {"request.OPEN", 1}}),
              IsOkAndHolds(UnorderedElementsAre(Pair("request.LOOKUP", 2))));
  EXPECT_THAT(Delta(lookups, both),
              StatusIs(absl::StatusCode::kNotFound,
                       HasSubstr("request.OPEN is absent from the first")));
  EXPECT_THAT(Delta(both, lookups),
              StatusIs(absl::StatusCode::kNotFound,
                       HasSubstr("request.OPEN is absent from the second")));
}

// A window that holds only the kernel's FORGETs holds no request anyone made;
// what else it holds, requests and backing calls, stays.
TEST(DaemonCostsTest, WithoutForgetsLeavesEveryOtherCost) {
  constexpr uint64_t kForgets = 2;
  constexpr uint64_t kLookups = 3;
  constexpr uint64_t kCalls = 4;
  Costs window = {{"request.FORGET", kForgets},
                  {"request.BATCH_FORGET", 1},
                  {"request.LOOKUP", kLookups},
                  {std::string(kBackingCalls), kCalls}};
  EXPECT_THAT(WithoutForgets(window),
              UnorderedElementsAre(Pair("request.LOOKUP", kLookups),
                                   Pair(kBackingCalls, kCalls)));
  EXPECT_THAT(WithoutForgets({{"request.BATCH_FORGET", 1}}), IsEmpty());
}

}  // namespace
}  // namespace dcfs
