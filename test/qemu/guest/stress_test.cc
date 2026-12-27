// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// xfstests' fsx and fsstress on dcfs: fsx checks each byte it reads of one file
// against its own model, fsstress does random operations on names and data from
// several processes. What dcfs then serves must be what the backing filesystem
// has. fsstress exits 0 whatever its operations returned, so the test prints
// how each ended and judges that (FsstressWorked). What a FUSE mount cannot do
// is in test/qemu/README.md.
//
// --size= names a size (kSizes); --stress_ops=, --stress_fsx_ops=,
// --stress_seed= and --stress_fsx_seed= replace its numbers, to replay a run.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/reclaim.h"
#include "test/qemu/guest/stress_checks.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;

constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kTestutil = "/test/data/testutil";
constexpr std::string_view kFsx = "/test/data/fsx";
constexpr std::string_view kFsstress = "/test/data/fsstress";

struct Size {
  std::string_view name;
  int64_t processes;   // fsstress -p
  int64_t operations;  // fsstress -n, of each process
  int64_t seed;
  int64_t fsx_operations;
  int64_t fsx_length;  // the longest that fsx makes its file
  int64_t fsx_seed;
  // The others write more than the guest has memory: the reclaim, with its
  // FORGETs, is part of what they stress, and no check needs an entry to stay.
  bool fits_in_memory;
};

// chosen: what each tier's time allows.
constexpr Size kSizes[] = {
    {.name = "short",
     .processes = 4,
     .operations = 250,
     .seed = 1,
     .fsx_operations = 2500,
     .fsx_length = 128 << 10,
     .fsx_seed = 1,
     .fits_in_memory = true},
    {.name = "long",
     .processes = 8,
     .operations = 1500,
     .seed = 20260101,
     .fsx_operations = 20000,
     .fsx_length = 1 << 20,
     .fsx_seed = 20260101,
     .fits_in_memory = false},
    {.name = "random",
     .processes = 8,
     .operations = 5000,
     .seed = 20260101,
     .fsx_operations = 50000,
     .fsx_length = 1 << 20,
     .fsx_seed = 20260101,
     .fits_in_memory = false},
};
// Of all the operations, one in this many at least is a success of each of the
// main kinds.
constexpr int64_t kOneOfEachIn = 500;

// From `--size` and the flags that change it; none fails the test.
constinit Size size = {};

class StressTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_GT(size.processes, 0) << "no --size";
    ASSERT_THAT(Mkdir(source_), IsOk());
    ASSERT_THAT(Start(), IsOk());
  }

  void TearDown() override {
    if (mount_ == nullptr) return;
    if (HasFailure()) {
      ASSERT_OK_AND_ASSIGN(std::string log, mount_->Log());
      absl::PrintF("dcfs's log:\n%s\n", log);
    }
    EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  absl::Status Start() {
    ASSIGN_OR_RETURN(mount_, StartDcfsMount({.source = source_,
                                             .mountpoint = std::string(kMnt),
                                             .cache_db = "/tmp/cache.db"}));
    return absl::OkStatus();
  }

  void RunFsx() {
    std::string served = absl::StrCat(kMnt, "/fsx.dat");
    ASSERT_OK_AND_ASSIGN(
        ProgramRun fsx,
        RunProgram(kFsx,
                   std::vector<std::string>{
                       "fsx", "-N", absl::StrCat(size.fsx_operations), "-S",
                       absl::StrCat(size.fsx_seed), "-l",
                       absl::StrCat(size.fsx_length), "-P", "/tmp", served},
                   Capture::kOutput));
    EXPECT_EQ(fsx.wait_status, 0) << DescribeWaitStatus(fsx.wait_status);
    EXPECT_THAT(FsxCompleted(fsx.output, size.fsx_operations), IsOk());
    // What dcfs lacks, on each of the filesystems: fsx turns a feature off when
    // its first use says that it is not there. One that leaves this list is one
    // that dcfs has gained, and that fsx now tests.
    EXPECT_THAT(FsxDisabled(fsx.output),
                ElementsAre("atomic writes need O_DIRECT (-Z)",
                            "filesystem does not support clone range",
                            "filesystem does not support dedupe range",
                            "filesystem does not support dontcache IO",
                            "filesystem does not support exchange range",
                            "filesystem does not support fallocate mode "
                            "FALLOC_FL_COLLAPSE_RANGE",
                            "filesystem does not support fallocate mode "
                            "FALLOC_FL_INSERT_RANGE",
                            "filesystem does not support fallocate mode "
                            "FALLOC_FL_UNSHARE_RANGE",
                            "filesystem does not support fallocate mode "
                            "FALLOC_FL_WRITE_ZEROES"));
    ASSERT_THAT(mount_->Alive(), IsOk());
    EXPECT_THAT(SameContents(served, absl::StrCat(source_, "/fsx.dat")),
                IsOk());
  }

  void RunFsstress() {
    std::string served = absl::StrCat(kMnt, "/fsstress");
    ASSERT_THAT(Mkdir(served), IsOk());
    // The operations of frequency 0 are XFS's ioctls, which never reach the
    // backing filesystem.
    ASSERT_OK_AND_ASSIGN(
        ProgramRun fsstress,
        RunProgram(
            kFsstress,
            std::vector<std::string>{
                "fsstress", "-d", served, "-p", absl::StrCat(size.processes),
                "-n", absl::StrCat(size.operations), "-s",
                absl::StrCat(size.seed), "-v", "-f", "bulkstat=0", "-f",
                "bulkstat1=0", "-f", "resvsp=0", "-f", "unresvsp=0"},
            Capture::kStdout));
    EXPECT_EQ(fsstress.wait_status, 0)
        << DescribeWaitStatus(fsstress.wait_status);
    FsstressResults results = ReadFsstressLog(fsstress.output);
    absl::PrintF("fsstress, each operation by errno (0: it succeeded):\n");
    for (const auto &[ended, count] : results) {
      absl::PrintF("%s %d %d\n", ended.first, ended.second, count);
    }
    EXPECT_THAT(FsstressWorked(results,
                               size.processes * size.operations / kOneOfEachIn),
                IsOk());
    ASSERT_THAT(mount_->Alive(), IsOk());
    ExpectServedAsBacking("/fsstress");
  }

  // Reads both trees at once, on a CPU each: that is nearly all of the time.
  void ExpectServedAsBacking(std::string_view below) {
    std::future<absl::StatusOr<std::vector<std::string>>> backing =
        std::async(std::launch::async, [this, below] {
          return TreeDigest(kTestutil, absl::StrCat(source_, below));
        });
    absl::StatusOr<std::vector<std::string>> served =
        TreeDigest(kTestutil, absl::StrCat(kMnt, below));
    absl::StatusOr<std::vector<std::string>> expected = backing.get();
    ASSERT_THAT(served, IsOk());
    ASSERT_THAT(expected, IsOk());
    EXPECT_THAT(SameTree(*served, *expected), IsOk());
  }

  std::string source_ = absl::StrCat(TestTmp(), "/src");
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

// Three times: as fsx and fsstress left it, when the kernel's caches, whose
// entries never expire, answer most of it; from dcfs's own cache; and from a
// new daemon.
TEST_F(StressTest, WhatIsServedIsTheBackingFilesystems) {
  absl::PrintF("fsstress -p %d -n %d -s %d; fsx -N %d -l %d -S %d\n",
               size.processes, size.operations, size.seed, size.fsx_operations,
               size.fsx_length, size.fsx_seed);
  // First, while the filesystem has room: fsstress fills it.
  ASSERT_NO_FATAL_FAILURE(RunFsx());
  ASSERT_NO_FATAL_FAILURE(RunFsstress());
  {
    SCOPED_TRACE("both, from the kernel's caches");
    ASSERT_NO_FATAL_FAILURE(ExpectServedAsBacking(""));
  }
  {
    SCOPED_TRACE("from dcfs's cache");
    ASSERT_THAT(DropCachesQuiesced(source_), IsOk());
    ASSERT_NO_FATAL_FAILURE(ExpectServedAsBacking(""));
  }
  {
    SCOPED_TRACE("after a restart");
    ASSERT_THAT(mount_->Unmount(), IsOk());
    ASSERT_THAT(Start(), IsOk());
    ASSERT_NO_FATAL_FAILURE(ExpectServedAsBacking(""));
  }
  EXPECT_THAT(mount_->Alive(), IsOk());
  if (size.fits_in_memory) EXPECT_THAT(NothingReclaimed(), IsOk());
}

// Whether `argument` is one the test knows, with a value it can have.
bool TakeFlag(std::string_view argument) {
  std::pair<std::string_view, std::string_view> flag =
      absl::StrSplit(argument, absl::MaxSplits('=', 1));
  if (flag.first == "--size") {
    const auto *absl_nonnull named =
        std::ranges::find(kSizes, flag.second, &Size::name);
    if (named == std::end(kSizes)) return false;
    size = *named;
    return true;
  }
  struct Number {
    std::string_view name;
    int64_t *absl_nonnull value;
  };
  Number numbers[] = {
      {.name = "--stress_ops", .value = &size.operations},
      {.name = "--stress_fsx_ops", .value = &size.fsx_operations},
      {.name = "--stress_seed", .value = &size.seed},
      {.name = "--stress_fsx_seed", .value = &size.fsx_seed}};
  for (const Number &number : numbers) {
    if (flag.first == number.name) {
      return absl::SimpleAtoi(flag.second, number.value);
    }
  }
  // The harness's own.
  return flag.first == "--time-travel";
}

}  // namespace
}  // namespace dcfs

int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  ::testing::InitGoogleTest(&argc, argv);
  for (std::string_view argument :
       dcfs::SpanOf(argv, static_cast<size_t>(argc)).subspan(1)) {
    if (!dcfs::TakeFlag(argument)) {
      absl::FPrintF(stderr, "stress_test: '%s' is no flag of it\n", argument);
      return 2;
    }
  }
  return RUN_ALL_TESTS();
}
