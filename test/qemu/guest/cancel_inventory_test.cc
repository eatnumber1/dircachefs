// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The cancellation inventory (test/qemu/README.md): the time of each request
// path that can wait on the backing filesystem, when each read and write of
// its disk takes as long as a seek; the cache is on a fast disk. The guest's
// clock is virtual, so a time is a function of the workload and of what dcfs
// does for it. The TT-LOG lines carry the times to uml_runner, which holds them
// to guest/cancel_inventory.expected (README.md, "Expected numbers").
//
// A spin-up, the first I/O to a sleeping disk, is not something a delay can
// make: it adds seconds to the first cold step after idling.
#include <csignal>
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
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/environment.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/reclaim.h"
#include "test/qemu/guest/slow_backing.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr std::string_view kDisk = "/dev/vdb";
constexpr std::string_view kSource = "/tmp/src";
constexpr std::string_view kMnt = "/mnt";
constexpr int kDelayMs = 10;  // chosen: a seek of a spinning disk
constexpr int kEntries = 2000;
constexpr int kBig = 20000;
constexpr int kFiles = 500;

// The time since boot in ms, which /proc/uptime gives in steps of 10 ms.
absl::StatusOr<int64_t> UptimeMs() {
  ASSIGN_OR_RETURN(std::string uptime, ReadProcFile("/proc/uptime"));
  std::vector<std::string_view> fields =
      absl::StrSplit(uptime, absl::ByAnyChar(". "));
  int64_t seconds = 0;
  int64_t hundredths = 0;
  if (fields.size() < 2 || !absl::SimpleAtoi(fields[0], &seconds) ||
      !absl::SimpleAtoi(fields[1], &hundredths)) {
    return FailedPreconditionErrorBuilder() << "/proc/uptime: " << uptime;
  }
  constexpr int64_t kMsPerSecond = 1000;
  constexpr int64_t kMsPerHundredth = 10;
  return (seconds * kMsPerSecond) + (hundredths * kMsPerHundredth);
}

absl::Status DropAllCaches() { return DropCaches(kSource); }

// Runs `command`, whose output nobody reads.
absl::Status Quietly(const std::vector<std::string> &command) {
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(command.front(), command, Capture::kStdout));
  if (run.wait_status == 0) return absl::OkStatus();
  return FailedPreconditionErrorBuilder()
         << command.front() << ": " << DescribeWaitStatus(run.wait_status);
}

void Timed(std::string_view step, absl::FunctionRef<absl::Status()> operation) {
  ASSERT_OK_AND_ASSIGN(int64_t start, UptimeMs());
  ASSERT_THAT(operation(), IsOk()) << step;
  ASSERT_OK_AND_ASSIGN(int64_t end, UptimeMs());
  absl::PrintF("TT-LOG cancel_inventory %s %d ms\n", step, end - start);
}

void Timed(std::string_view step, const std::vector<std::string> &command) {
  Timed(step, [&] { return Quietly(command); });
}

// Timed, with the kernel's caches dropped first.
void TimedCold(std::string_view step, const std::vector<std::string> &command) {
  ASSERT_THAT(DropAllCaches(), IsOk());
  Timed(step, command);
}

std::string Mounted(std::string_view path) { return absl::StrCat(kMnt, path); }

// The command that writes `blocks` blocks of `block` to `file`; `last`, if any,
// is one more argument of dd's.
std::vector<std::string> Dd(std::string_view file, std::string_view block,
                            int blocks, std::string_view last = "") {
  std::vector<std::string> command = {
      "/bin/dd", "if=/dev/zero", absl::StrCat("of=", Mounted(file)),
      absl::StrCat("bs=", block), absl::StrCat("count=", blocks)};
  if (!last.empty()) command.emplace_back(last);
  return command;
}

absl::Status MakeFiles(std::string_view directory, std::string_view contents) {
  RETURN_IF_ERROR(Mkdir(directory));
  for (int i = 0; i < kFiles; ++i) {
    RETURN_IF_ERROR(WriteFile(absl::StrCat(directory, "/f", i), contents));
  }
  return absl::OkStatus();
}

class CancelInventoryTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(
        MountSlow(kDisk, kSource, kDelayMs,
                  []() -> absl::Status {
                    RETURN_IF_ERROR(MakeBenchmarkTree(kSource, kEntries, kBig));
                    return Mkdir(absl::StrCat(kSource, "/w"));
                  }),
        IsOk());
  }

  void TearDown() override {
    // no-reclaim.
    EXPECT_THAT(NothingReclaimed(), IsOk());
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
    EXPECT_THAT(UnmountSlow(kSource), IsOk());
  }

  // Starts dcfs, with the kernel's caches cold, and reports the time until it
  // serves. Its counters are a file of its own, where guest/init sums them.
  void TimedStart(std::string_view step) {
    ASSERT_OK_AND_ASSIGN(auto environment, ReadEnvironment());
    daemon_.counters =
        absl::StrCat(environment["DCFS_COUNTERS_DIR"], "/daemon.", step);
    ASSERT_THAT(CountInto(daemon_.counters), IsOk());
    ASSERT_THAT(DropAllCaches(), IsOk());
    Timed(step, [&]() -> absl::Status {
      ASSIGN_OR_RETURN(
          mount_,
          StartDcfsMount({.source = std::string(kSource),
                          .mountpoint = std::string(kMnt),
                          .cache_db = absl::StrCat(TestTmp(), "/dcfs.db")}));
      return absl::OkStatus();
    });
    ASSERT_NE(mount_, nullptr);
    ASSERT_OK_AND_ASSIGN(daemon_.pid, mount_->Running());
  }

  // SIGTERM to the daemon's end: DESTROY and the end of the run.
  absl::Status Stop() {
    RETURN_IF_ERROR(syscalls::kill(daemon_.pid, SIGTERM));
    ASSIGN_OR_RETURN(int wait_status, mount_->Reap());
    if (wait_status == 0) return absl::OkStatus();
    return FailedPreconditionErrorBuilder()
           << "dcfs: " << DescribeWaitStatus(wait_status);
  }

  // The steps that read.
  static void ReadPaths() {
    // Each level down is populated: its names read, then every one probed.
    TimedCold("cold-lookup-depth3", {"/bin/stat", Mounted("/t/000/00/f00")});
    // A neighbour, which that has cached.
    TimedCold("warm-lookup", {"/bin/stat", Mounted("/t/000/00/f01")});
    // One population: the names alone, no stat.
    TimedCold("cold-populate-big", {"/bin/find", Mounted("/big"), "-maxdepth",
                                    "1", "-name", "nomatch"});
    // The backing filesystem's own share, for comparison.
    TimedCold("backing-only-cold-ls-l-big",
              {"/bin/ls", "-l", absl::StrCat(kSource, "/big")});
    // From dcfs's cache.
    TimedCold("warm-readdirplus-stat-big", {"/bin/ls", "-l", Mounted("/big")});
    TimedCold("cold-open-read", {"/bin/cat", Mounted("/t/000/01/f02")});
  }

  // The steps that change a directory that dcfs has cached.
  static void NamePaths() {
    std::string made = Mounted("/t/000/02/new");
    std::string renamed = Mounted("/t/000/02/renamed");
    ASSERT_THAT(Quietly({"/bin/ls", Mounted("/t/000/02")}), IsOk());
    ASSERT_THAT(DropAllCaches(), IsOk());
    Timed("create", [&] { return WriteFile(made); });
    TimedCold("rename", {"/bin/mv", made, renamed});
    TimedCold("unlink", {"/bin/rm", renamed});
  }

  // Written data goes through the kernel (passthrough); the FSYNC is the
  // backing's, and a durable point of the cache.
  static void DataPaths() {
    constexpr int kMebibytes = 32;
    Timed("write-32m", Dd("/w/a", "1M", kMebibytes));
    Timed("fsync-after-32m", Dd("/w/b", "4096", 1, "conv=fsync"));
    Timed("write-fsync-32m", Dd("/w/c", "1M", kMebibytes, "conv=fsync"));
    // The kernel's read-ahead of a passthrough file.
    TimedCold("cold-read-32m", {"/bin/cat", Mounted("/w/a")});
  }

  DaemonCounters daemon_ = {.counters = "", .mount = std::string(kMnt)};
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

TEST_F(CancelInventoryTest, EveryPathThatWaitsOnTheBacking) {
  ASSERT_NO_FATAL_FAILURE(TimedStart("start-new-cache"));
  ASSERT_NO_FATAL_FAILURE(ReadPaths());
  ASSERT_NO_FATAL_FAILURE(NamePaths());
  ASSERT_NO_FATAL_FAILURE(DataPaths());

  // Files to reconcile, their descriptors all released.
  ASSERT_THAT(MakeFiles(Mounted("/w/many"), "x\n"), IsOk());
  ASSERT_THAT(WaitForReleases(daemon_), IsOk());
  ASSERT_NO_FATAL_FAILURE(Timed(absl::StrCat("destroy-finishrun-", kFiles),
                                [&] { return Stop(); }));
  ASSERT_THAT(RunCommand({"/bin/umount", std::string(kMnt)}), IsOk());
  // With the dirty rows of those files carried over.
  ASSERT_NO_FATAL_FAILURE(TimedStart("start-clean"));

  // As after a loss of power: files made and not synced, and cold caches.
  ASSERT_THAT(MakeFiles(Mounted("/w/dirty"), ""), IsOk());
  ASSERT_THAT(mount_->Crash(), IsOk());
  ASSERT_NO_FATAL_FAILURE(
      TimedStart(absl::StrCat("start-after-crash-", kFiles, "-dirty")));
}

}  // namespace
}  // namespace dcfs
