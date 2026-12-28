// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What CI's test driver does, case by case (tools/ci_driver_cases.h), against
// the goldens of tools/testdata/ci_test_driver/: the commands it gives the
// gate, what it writes to standard output and error, and its exit status.
// Those goldens are what the bash script it replaced did
// (the goldens were written by running that script over the same cases).
#include "tools/ci_test_driver.h"

#include <linux/limits.h>

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_driver_cases.h"
#include "tools/ci_system_host.h"
#include "tools/text_files.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr char kGoldens[] = "/test/data/testdata/ci_test_driver";
constexpr char kFakeQueryFile[] = "/fake/query-file";
constexpr size_t kTooLarge = 1 << 16;  // more than the 4 KiB tmpfs holds
// Where the gate command is in the argv of a call: tools/bazel CMD.
constexpr size_t kCommandIndex = 1;

// What goes wrong in a ScriptedHost, which the cases (they all succeed) leave
// out.
struct Faults {
  // The gate command (argv[4]) whose program cannot be started; the call is
  // recorded all the same.
  std::string unstartable_command = {};
  absl::Status make_directories = {};
  absl::Status temporary_file = {};
  absl::Status keep_logs = {};
};

// A CiHost whose programs are the CiGateDouble, whose files are in memory and
// whose output is recorded, both apart and in the order written.
class ScriptedHost : public CiHost {
 public:
  explicit ScriptedHost(CiCanned canned, Faults faults = {})
      : gate_(std::move(canned)), faults_(std::move(faults)) {}

  absl::StatusOr<CiProcessResult> Run(std::span<const std::string> argv,
                                      bool capture_stdout) override {
    CiReply reply = gate_.Handle(
        argv, [this](const std::string &) -> absl::StatusOr<std::string> {
          return query_file_;
        });
    if (argv.size() > kCommandIndex &&
        argv[kCommandIndex] == faults_.unstartable_command) {
      return absl::UnavailableError(
          absl::StrCat(argv[kCommandIndex], " cannot be started"));
    }
    if (capture_stdout) {
      Err(reply.err);
      return CiProcessResult{.exit_code = reply.exit_code, .output = reply.out};
    }
    Out(reply.out);
    Err(reply.err);
    return CiProcessResult{.exit_code = reply.exit_code};
  }
  absl::Status MakeDirectories(std::string_view path) override {
    made_directory_ = std::string(path);
    return faults_.make_directories;
  }
  absl::StatusOr<std::string> WriteTemporaryFile(
      std::string_view contents) override {
    if (!faults_.temporary_file.ok()) return faults_.temporary_file;
    query_file_ = std::string(contents);
    return std::string(kFakeQueryFile);
  }
  void RemoveFile(std::string_view) override {}
  absl::StatusOr<std::string> ReadFile(std::string_view path) override {
    return InternalErrorBuilder() << path;
  }
  absl::Status WriteFile(std::string_view path, std::string_view,
                         OldText) override {
    return InternalErrorBuilder() << path;
  }
  absl::Status KeepTestLogs(std::string_view label) override {
    kept_ += absl::StrCat("logs kept: ", label, "\n");
    return faults_.keep_logs;
  }
  std::string AcceleratorLine() override { return "accelerator: (stand-in)"; }
  void Out(std::string_view text) override {
    out_ += text;
    output_ += text;
  }
  void Err(std::string_view text) override { output_ += text; }

  CiOutcome Finish(int exit_code) const {
    return {.exit_code = exit_code,
            .out = out_,
            .output = output_,
            .calls = absl::StrCat(gate_.log(), kept_),
            .made_directory = made_directory_};
  }

 private:
  CiGateDouble gate_;
  Faults faults_;
  std::string query_file_;
  std::string kept_;
  std::string out_;
  std::string output_;
  std::string made_directory_;
};

TEST(CiTestDriverTest, EveryCaseDoesWhatItsGoldenSays) {
  std::vector<CiCase> cases = CiCases();
  ASSERT_FALSE(cases.empty());
  for (const CiCase &test_case : cases) {
    ScriptedHost host(test_case.canned);
    int exit_code =
        DriveCiTest(test_case.args,
                    {.kvm = test_case.kvm, .profile = test_case.profile}, host);
    absl::StatusOr<std::string> golden = ReadFileToString(
        absl::StrCat(kGoldens, "/", test_case.name, ".golden"));
    ASSERT_TRUE(golden.ok()) << test_case.name << ": " << golden.status();
    EXPECT_EQ(CiGolden(test_case, host.Finish(exit_code)), *golden)
        << test_case.name;
  }
}

// On 2026-12-22 the nightly sanitizer job of the kernel variants would have run
// 56 of its 81 tests, without the one it was written for, and been green.
TEST(CiTestDriverTest, AManualTestOfTheTagThatCannotRunIsRefused) {
  CiCanned canned;
  canned.labels_of_size = {{"small", {"//t:a_test", "//t:b_test"}}};
  canned.incompatible = {"//t:b_test"};
  std::vector<std::string> args = {"--config=asan", "--tag=t",
                                   "--include-manual", "--sizes=small"};
  ScriptedHost host(canned);
  int exit_code = DriveCiTest(args, {.kvm = true}, host);
  CiOutcome outcome = host.Finish(exit_code);
  EXPECT_EQ(exit_code, 1);
  EXPECT_THAT(outcome.output,
              HasSubstr("1 of the 2 tests of tag t cannot run in this "
                        "configuration (--config=asan), and no other job runs "
                        "them: //t:b_test\nfix: "));
  EXPECT_THAT(outcome.calls, Not(HasSubstr("[test]")));
}

// Without --include-manual another job may run the test: Bazel skips it, as
// it does of the whole suite.
TEST(CiTestDriverTest, AnIncompatibleTestOfATagWithoutManualIsLeftOut) {
  CiCanned canned;
  canned.labels_of_size = {{"small", {"//t:a_test", "//t:b_test"}}};
  canned.incompatible = {"//t:b_test"};
  std::vector<std::string> args = {"--config=asan", "--tag=t", "--sizes=small",
                                   "--list"};
  ScriptedHost host(canned);
  int exit_code = DriveCiTest(args, {.kvm = true}, host);
  EXPECT_EQ(exit_code, 0);
  EXPECT_EQ(host.Finish(exit_code).out, "//t:a_test\n");
}

// A run that has BuildBuddy's executors, whose commands end with `statuses`.
CiOutcome DriveWithExecutors(std::vector<int> statuses) {
  CiCanned canned;
  canned.labels_of_size = {{"small", {"//t:a_test"}}};
  canned.first_test_statuses = std::move(statuses);
  std::vector<std::string> args = {"--config=asan", "--shard=0/1",
                                   "--sizes=small"};
  ScriptedHost host(canned);
  int exit_code = DriveCiTest(
      args, {.kvm = true, .executors = true, .profile = "p.json.gz"}, host);
  return host.Finish(exit_code);
}

// The `bazel test` commands in the log of the calls.
int CountOfTests(std::string_view calls) {
  constexpr std::string_view kTest = "\n  [test]\n";
  int count = 0;
  for (size_t at = calls.find(kTest); at != std::string_view::npos;
       at = calls.find(kTest, at + 1)) {
    ++count;
  }
  return count;
}

// Run 52225192886: a runner compiled for about half an hour of each sanitizer
// shard, and half of the tests' time was of tests that boot no guest.
TEST(CiTestDriverTest, BuildBuddyBuildsAndRunsWhatNeedsNoGuest) {
  CiOutcome outcome = DriveWithExecutors({0, 0});
  EXPECT_EQ(outcome.exit_code, 0);
  EXPECT_EQ(CountOfTests(outcome.calls), 2);
  constexpr std::string_view kExecutors =
      "  [--execution_log_compact_file=p-executors.execlog.zst]\n"
      "  [--config=executors]\n"
      "  [--nobuild_tests_only]\n"
      "  [--test_tag_filters=-cpu:1,-cpu:2,-cpu:3,-cpu:4]\n"
      "  [--config=asan]\n  [--]\n  [//t:a_test]\n";
  constexpr std::string_view kHere =
      "  [--execution_log_compact_file=p.execlog.zst]\n"
      "  [--test_tag_filters=cpu:1,cpu:2,cpu:3,cpu:4]\n"
      "  [--config=asan]\n  [--]\n  [//t:a_test]\n";
  EXPECT_THAT(outcome.calls, HasSubstr(kExecutors));
  EXPECT_THAT(outcome.calls, HasSubstr(kHere));
  EXPECT_LT(outcome.calls.find(kExecutors), outcome.calls.find(kHere));
}

TEST(CiTestDriverTest, ARunInTwoCommandsFailsWithEither) {
  struct Statuses {
    std::vector<int> commands;
    int run;
  };
  // 1: a build failed; 3: a test failed; 4: there was no test to run.
  for (const Statuses &statuses : std::vector<Statuses>{
           {.commands = {3, 0}, .run = 3},
           {.commands = {1, 0}, .run = 1},
           {.commands = {0, 3}, .run = 3},
           {.commands = {3, 4}, .run = 3},
           {.commands = {4, 3}, .run = 3},
           {.commands = {0, 4}, .run = 0},
           {.commands = {4, 0}, .run = 0},
           {.commands = {4, 4}, .run = 4},
       }) {
    CiOutcome outcome = DriveWithExecutors(statuses.commands);
    EXPECT_EQ(outcome.exit_code, statuses.run)
        << statuses.commands[0] << " " << statuses.commands[1];
    EXPECT_EQ(CountOfTests(outcome.calls), 2);
  }
}

// 34 and 39 are Bazel's when BuildBuddy fails: the shard is tested as without
// it.
TEST(CiTestDriverTest, WithoutAnAnswerOfBuildBuddyThisMachineTestsAll) {
  for (int failure : {34, 39}) {
    CiOutcome outcome = DriveWithExecutors({failure, 0});
    EXPECT_EQ(outcome.exit_code, 0);
    EXPECT_EQ(CountOfTests(outcome.calls), 2);
    EXPECT_THAT(outcome.calls,
                HasSubstr("  [--execution_log_compact_file=p.execlog.zst]\n"
                          "  [--config=asan]\n  [--]\n"));
    EXPECT_THAT(outcome.output,
                HasSubstr("this machine builds and tests everything\n"));
  }
}

TEST(CiTestDriverTest, AnyOtherFailureOfTheFirstCommandEndsTheRun) {
  constexpr int kInterrupted = 8;
  CiOutcome outcome = DriveWithExecutors({kInterrupted});
  EXPECT_EQ(outcome.exit_code, kInterrupted);
  EXPECT_EQ(CountOfTests(outcome.calls), 1);
}

// The whole suite is a pattern with tag filters of its own, which those of the
// two commands would replace.
TEST(CiTestDriverTest, TheWholeSuiteIsOneCommandWithExecutorsToo) {
  ScriptedHost host(CiCanned{});
  std::vector<std::string> args = {"--config=asan"};
  int exit_code = DriveCiTest(args, {.kvm = true, .executors = true}, host);
  CiOutcome outcome = host.Finish(exit_code);
  EXPECT_EQ(exit_code, 0);
  EXPECT_EQ(CountOfTests(outcome.calls), 1);
  EXPECT_THAT(outcome.calls,
              HasSubstr("  [--test_tag_filters=-llvm_static_analyzer]\n"));
}

// The three long tests of the table (tools/ci_test_weights.h) sit at positions
// 0, 3 and 6 of the sorted listing: dealt by position they would all be shard
// 0's (966 s of 972), dealt by weight each shard gets one. The run before
// this change dealt presubmit's shards 2253 s, 3590 s and 2606 s (serial test
// time, run 50861432183).
TEST(CiTestDriverShardTest, LongTestsAreSpreadOverTheShardsByTheirSeconds) {
  constexpr int kShards = 3;
  constexpr size_t kTargets = 7;
  CiCanned canned;
  canned.labels_of_size = {
      {"small",
       {"//formal:kcache_expiring_test", "//g:f1", "//g:f2",
        "//test/qemu:trace_removed_test", "//test/qemu:trace_s1",
        "//test/qemu:trace_s2", "//test/qemu:trace_write_test"}}};
  std::vector<std::string> longs = {"//formal:kcache_expiring_test",
                                    "//test/qemu:trace_removed_test",
                                    "//test/qemu:trace_write_test"};
  size_t dealt = 0;
  for (int index = 0; index < kShards; ++index) {
    ScriptedHost host(canned);
    std::vector<std::string> args = {
        absl::StrCat("--shard=", index, "/", kShards), "--sizes=small",
        "--list"};
    int exit_code = DriveCiTest(args, {.kvm = true, .profile = ""}, host);
    ASSERT_EQ(exit_code, 0);
    std::string out = host.Finish(exit_code).out;
    size_t heavy = 0;
    for (const std::string &label : longs) {
      if (absl::StrContains(out, label + "\n")) ++heavy;
    }
    EXPECT_EQ(heavy, 1u) << "shard " << index << ":\n" << out;
    dealt += static_cast<size_t>(std::ranges::count(out, '\n'));
  }
  EXPECT_EQ(dealt, kTargets) << "every target is dealt to exactly one shard";
}

// The nightly kernels-nightly job's deal (//test/qemu:kernel_variants.bzl): the
// 350 (6.12) and 361 (7.3) kernel variants over two shards each. Only the
// variants that take 20 s or more on CI, and the long manual ones whose time
// is assumed, have a row of tools/ci_test_weights.h; the rest are fillers of
// the default weight. The lists are what the deal gives each shard by those
// weights (the serial seconds of the shards, by the rows: 9588 s and 9585 s
// for 6.12, 9635 s and 9636 s for 7.3); dealt by position, 13 of the heavy
// ones would be shard 0's and the stress_random tests all on one.
// 6-12 shard 0: 12 heavy, 168 tests in all, 9588 s
constexpr std::string_view kKernel612Shard0[] = {
    "//dcfs:dir_cache_fs_test_6_12",
    "//test/qemu:fault_ace_mixed_long_test_btrfs_6_12",
    "//test/qemu:fault_ace_mixed_long_test_xfs_6_12",
    "//test/qemu:fault_ace_mixed_test_ext4_6_12",
    "//test/qemu:fault_ace_mixed_test_xfs_6_12",
    "//test/qemu:fault_power_kill_test_ext4_6_12",
    "//test/qemu:pjdfstest_rename2_test_ext4_6_12",
    "//test/qemu:pjdfstest_rename_test_btrfs_6_12",
    "//test/qemu:sqlite_durability_test_ext4_6_12",
    "//test/qemu:sqlite_durability_test_xfs_6_12",
    "//test/qemu:stress_random_test_btrfs_6_12",
    "//test/qemu:stress_random_test_xfs_6_12",
};
// 6-12 shard 1: 27 heavy, 182 tests in all, 9585 s
constexpr std::string_view kKernel612Shard1[] = {
    "//test/qemu:cthon04_tlock1_ext4_nfs3_6_12",
    "//test/qemu:cthon04_tlock1_ext4_nfs4_6_12",
    "//test/qemu:deployment_systemd_test_6_12",
    "//test/qemu:fault_ace_test_ext4_6_12",
    "//test/qemu:fault_ace_mixed_long_test_ext4_6_12",
    "//test/qemu:fault_ace_mixed_test_btrfs_6_12",
    "//test/qemu:fault_power_kill_test_btrfs_6_12",
    "//test/qemu:fault_power_kill_test_xfs_6_12",
    "//test/qemu:idle_short_test_ext4_6_12",
    "//test/qemu:idle_short_test_xfs_6_12",
    "//test/qemu:pjdfstest_rename2_test_btrfs_6_12",
    "//test/qemu:pjdfstest_rename2_test_xfs_6_12",
    "//test/qemu:pjdfstest_rename_test_ext4_6_12",
    "//test/qemu:pjdfstest_rename_test_xfs_6_12",
    "//test/qemu:pjdfstest_rest_test_btrfs_6_12",
    "//test/qemu:pjdfstest_rest_test_ext4_6_12",
    "//test/qemu:pjdfstest_rest_test_xfs_6_12",
    "//test/qemu:pressure_probe_test_6_12",
    "//test/qemu:run_qemu_verdict_cc_test_6_12",
    "//test/qemu:sqlite_durability_test_btrfs_6_12",
    "//test/qemu:stress_long_test_btrfs_6_12",
    "//test/qemu:stress_long_test_ext4_6_12",
    "//test/qemu:stress_long_test_xfs_6_12",
    "//test/qemu:stress_random_test_ext4_6_12",
    "//test/qemu:sync_point_cost_test_6_12",
    "//test/qemu:sysrq_hang_test_6_12",
    "//test/qemu:sysrq_spin_test_6_12",
};
constexpr int kKernel612Fillers = 311;
constexpr size_t kKernel612Shard0Size = 168;
constexpr size_t kKernel612Shard1Size = 182;
// 7-3 shard 0: 13 heavy, 173 tests in all, 9635 s
constexpr std::string_view kKernel73Shard0[] = {
    "//dcfs:dir_cache_fs_test_latest",
    "//test/qemu:fault_ace_mixed_long_test_btrfs_latest",
    "//test/qemu:fault_ace_mixed_long_test_xfs_latest",
    "//test/qemu:fault_ace_mixed_test_btrfs_latest",
    "//test/qemu:fault_power_kill_test_btrfs_latest",
    "//test/qemu:nfs_backing_test_latest",
    "//test/qemu:pjdfstest_rename2_test_btrfs_latest",
    "//test/qemu:pjdfstest_rename2_test_xfs_latest",
    "//test/qemu:pjdfstest_rename_test_ext4_latest",
    "//test/qemu:pjdfstest_rename_test_xfs_latest",
    "//test/qemu:sqlite_durability_test_btrfs_latest",
    "//test/qemu:stress_random_test_btrfs_latest",
    "//test/qemu:stress_random_test_xfs_latest",
};
// 7-3 shard 1: 27 heavy, 188 tests in all, 9636 s
constexpr std::string_view kKernel73Shard1[] = {
    "//test/qemu:cthon04_tlock1_ext4_nfs3_latest",
    "//test/qemu:cthon04_tlock1_ext4_nfs4_latest",
    "//test/qemu:deployment_systemd_test_latest",
    "//test/qemu:fault_ace_test_ext4_latest",
    "//test/qemu:fault_ace_mixed_long_test_ext4_latest",
    "//test/qemu:fault_ace_mixed_test_xfs_latest",
    "//test/qemu:fault_power_kill_test_ext4_latest",
    "//test/qemu:fault_power_kill_test_xfs_latest",
    "//test/qemu:idle_short_test_btrfs_latest",
    "//test/qemu:idle_short_test_ext4_latest",
    "//test/qemu:idle_short_test_xfs_latest",
    "//test/qemu:pjdfstest_rename2_test_ext4_latest",
    "//test/qemu:pjdfstest_rename_test_btrfs_latest",
    "//test/qemu:pjdfstest_rest_test_btrfs_latest",
    "//test/qemu:pjdfstest_rest_test_ext4_latest",
    "//test/qemu:pjdfstest_rest_test_xfs_latest",
    "//test/qemu:pressure_probe_test_latest",
    "//test/qemu:run_qemu_verdict_cc_test_latest",
    "//test/qemu:sqlite_durability_test_ext4_latest",
    "//test/qemu:sqlite_durability_test_xfs_latest",
    "//test/qemu:stress_long_test_btrfs_latest",
    "//test/qemu:stress_long_test_ext4_latest",
    "//test/qemu:stress_long_test_xfs_latest",
    "//test/qemu:stress_random_test_ext4_latest",
    "//test/qemu:sync_point_cost_test_latest",
    "//test/qemu:sysrq_hang_test_latest",
    "//test/qemu:sysrq_spin_test_latest",
};
constexpr int kKernel73Fillers = 321;
constexpr size_t kKernel73Shard0Size = 173;
constexpr size_t kKernel73Shard1Size = 188;

std::vector<std::string> ListedShard(std::string_view tag, int index,
                                     std::vector<std::string> labels) {
  CiCanned canned;
  canned.labels_of_size = {{"large", std::move(labels)}};
  ScriptedHost host(canned);
  std::vector<std::string> args = {
      absl::StrCat("--tag=", tag), "--include-manual", "--sizes=large",
      absl::StrCat("--shard=", index, "/2"), "--list"};
  int exit_code = DriveCiTest(args, {.kvm = true, .profile = ""}, host);
  EXPECT_EQ(exit_code, 0);
  return absl::StrSplit(host.Finish(exit_code).out, '\n', absl::SkipEmpty());
}

void ExpectKernelDeal(std::string_view tag,
                      std::span<const std::string_view> shard0,
                      std::span<const std::string_view> shard1, int fillers,
                      size_t size0, size_t size1) {
  std::vector<std::string> all(shard0.begin(), shard0.end());
  all.insert(all.end(), shard1.begin(), shard1.end());
  for (int i = 0; i < fillers; ++i) {
    all.push_back(absl::StrCat("//t:filler_", absl::Dec(i, absl::kZeroPad3)));
  }
  std::vector<std::string> listed0 = ListedShard(tag, 0, all);
  std::vector<std::string> listed1 = ListedShard(tag, 1, all);
  EXPECT_EQ(listed0.size(), size0) << tag;
  EXPECT_EQ(listed1.size(), size1) << tag;
  for (std::string_view label : shard0) {
    EXPECT_TRUE(std::ranges::find(listed0, label) != listed0.end())
        << tag << " shard 0 lacks " << label;
  }
  for (std::string_view label : shard1) {
    EXPECT_TRUE(std::ranges::find(listed1, label) != listed1.end())
        << tag << " shard 1 lacks " << label;
  }
}

TEST(CiTestDriverShardTest, KernelVariantsAreDealtBySecondsOverTwoShards) {
  ExpectKernelDeal("dcfs-kernel-6-12", kKernel612Shard0, kKernel612Shard1,
                   kKernel612Fillers, kKernel612Shard0Size,
                   kKernel612Shard1Size);
  ExpectKernelDeal("dcfs-kernel-7-3", kKernel73Shard0, kKernel73Shard1,
                   kKernel73Fillers, kKernel73Shard0Size, kKernel73Shard1Size);
}

// Each CI shard has a disk cache of its own, so a test that changes shards is
// built and run again there. Dealt by position, one added test moved half of
// presubmit's shard 1 (of run 51200366265's 639 targets 337 were the run
// before's) and it took 110 minutes, not 36.
TEST(CiTestDriverShardTest, AnAddedTestLeavesTheOthersInTheirShards) {
  constexpr int kTests = 500;
  constexpr size_t kMayMove = 10;
  std::vector<std::string> before;
  before.reserve(kTests);
  for (int i = 0; i < kTests; ++i) {
    before.push_back(absl::StrCat("//t:test_", absl::Dec(i, absl::kZeroPad3)));
  }
  // The first of all in the sorted listing: it shifts every position.
  std::vector<std::string> after = before;
  after.emplace_back("//a:added_test");
  std::vector<std::string> dealt;
  size_t moved = 0;
  for (int index = 0; index < 2; ++index) {
    std::vector<std::string> now = ListedShard("t", index, after);
    dealt.insert(dealt.end(), now.begin(), now.end());
    for (const std::string &label : ListedShard("t", index, before)) {
      if (std::ranges::find(now, label) == now.end()) ++moved;
    }
  }
  EXPECT_LE(moved, kMayMove);
  EXPECT_THAT(dealt, testing::UnorderedElementsAreArray(after))
      << "every target is dealt to exactly one shard";
}

// The outcome of the driver on `args` over a host with `faults`.
struct Faulty {
  int exit_code = 0;
  CiOutcome outcome;
};

Faulty DriveWithFaults(std::vector<std::string> args, std::string profile,
                       Faults faults) {
  ScriptedHost host(CiCases().front().canned, std::move(faults));
  int exit_code =
      DriveCiTest(args, {.kvm = true, .profile = std::move(profile)}, host);
  return {.exit_code = exit_code, .outcome = host.Finish(exit_code)};
}

TEST(CiTestDriverFaultTest, AQueryThatCannotBeMadeSaysWhyAndFails) {
  Faulty run = DriveWithFaults({"--shard=0/1", "--sizes=small"}, "",
                               {.unstartable_command = "query"});
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.outcome.output,
              HasSubstr("test.sh: UNAVAILABLE: query cannot be started\n"
                        "test.sh: the query for targets that depend on the "
                        "static analyzer failed"));
  EXPECT_THAT(run.outcome.calls, Not(HasSubstr("[test]")));
}

TEST(CiTestDriverFaultTest, ATemporaryFileThatCannotBeMadeFailsTheListing) {
  Faulty run = DriveWithFaults({"--shard=0/1", "--sizes=small"}, "",
                               {.temporary_file = absl::InternalError("full")});
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.outcome.output, HasSubstr("test.sh: INTERNAL: full\n"));
  EXPECT_THAT(run.outcome.calls, Not(HasSubstr("[cquery]")));
}

TEST(CiTestDriverFaultTest, AProfileDirectoryThatCannotBeMadeRunsNoTest) {
  Faulty run = DriveWithFaults({"--config=fast"}, "out/job.json.gz",
                               {.make_directories = absl::InternalError("no")});
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.outcome.output, HasSubstr("test.sh: INTERNAL: no\n"));
  EXPECT_THAT(run.outcome.calls, Not(HasSubstr("[test]")));
  EXPECT_EQ(run.outcome.made_directory, "out");
}

TEST(CiTestDriverFaultTest, ABazelTestThatCannotStartStillKeepsTheLogs) {
  Faulty run =
      DriveWithFaults({"--config=fast"}, "", {.unstartable_command = "test"});
  EXPECT_EQ(run.exit_code, 127);
  EXPECT_THAT(run.outcome.output,
              HasSubstr("test.sh: UNAVAILABLE: test cannot be started\n"));
  EXPECT_THAT(run.outcome.calls, HasSubstr("logs kept: __config_fast\n"));
}

TEST(CiTestDriverFaultTest, LogsThatCannotBeKeptAreSaidAndChangeNoStatus) {
  Faulty run = DriveWithFaults(
      {"--config=fast"}, "",
      {.unstartable_command = "test", .keep_logs = absl::InternalError("ro")});
  EXPECT_EQ(run.exit_code, 127);
  EXPECT_THAT(run.outcome.output, HasSubstr("test.sh: INTERNAL: ro\n"));
}

TEST(CiTestDriverFaultTest, ACqueryThatCannotStartEndsTheRunBeforeTheTests) {
  Faulty run = DriveWithFaults({"--shard=0/1", "--sizes=small"}, "",
                               {.unstartable_command = "cquery"});
  EXPECT_NE(run.exit_code, 0);
  EXPECT_THAT(run.outcome.output, HasSubstr("cquery cannot be started"));
  EXPECT_THAT(run.outcome.calls, Not(HasSubstr("[test]")));
}

// The noisy job's arguments are longer than the name of a file may be.
TEST(CiTestDriverFaultTest, TheDirectoryOfTheLogsHasANameThatFits) {
  Faulty run = DriveWithFaults(
      {"--test_env=" + std::string(NAME_MAX, 'x'), "--config=fast"}, "",
      {.unstartable_command = "test"});
  std::string end = "___config_fast";
  EXPECT_THAT(run.outcome.calls,
              HasSubstr("logs kept: " +
                        std::string(NAME_MAX - end.size(), 'x') + end + "\n"));
}

TEST(SystemHostTest, RunsAProgramFoundOnPathAndCapturesItsOutput) {
  CiSystemHost host("/bin:/usr/bin", "/tmp");
  std::vector<std::string> echo = {"echo", "hello"};
  EXPECT_THAT(host.Run(echo, true),
              ::absl_testing::IsOkAndHolds(
                  AllOf(Field(&CiProcessResult::exit_code, 0),
                        Field(&CiProcessResult::output, "hello\n"))));
  std::vector<std::string> exit_three = {"sh", "-c", "exit 3"};
  EXPECT_THAT(
      host.Run(exit_three, false),
      ::absl_testing::IsOkAndHolds(Field(&CiProcessResult::exit_code, 3)));
  std::vector<std::string> killed = {"sh", "-c", "kill -9 $$"};
  EXPECT_THAT(host.Run(killed, false),
              ::absl_testing::IsOkAndHolds(
                  Field(&CiProcessResult::exit_code, 128 + 9)));
  std::vector<std::string> missing = {"no-such-program"};
  EXPECT_THAT(host.Run(missing, false),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(host.Run({}, false),
              ::absl_testing::StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(SystemHostTest, MakesNestedDirectoriesAndTemporaryFiles) {
  ASSERT_OK_AND_ASSIGN(std::string root, syscalls::mkdtemp("/tmp/host.XXXXXX"));
  CiSystemHost host("/bin", root);
  std::string nested = absl::StrCat(root, "/a/b/c");
  EXPECT_THAT(host.MakeDirectories(nested), ::absl_testing::IsOk());
  // Once more: a directory that exists is no error, as in mkdir -p.
  EXPECT_THAT(host.MakeDirectories(nested), ::absl_testing::IsOk());
  ASSERT_OK_AND_ASSIGN(std::string path,
                       host.WriteTemporaryFile("set(//a:b)\n"));
  EXPECT_THAT(ReadFileToString(path),
              ::absl_testing::IsOkAndHolds("set(//a:b)\n"));
  host.RemoveFile(path);
  EXPECT_THAT(ReadFileToString(path),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  std::string file = absl::StrCat(root, "/a/file");
  ASSERT_OK_AND_ASSIGN(std::string made, host.WriteTemporaryFile("x"));
  EXPECT_THAT(syscalls::rename(made, file), ::absl_testing::IsOk());
  EXPECT_THAT(host.MakeDirectories(file),
              ::absl_testing::StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(host.MakeDirectories(""),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  RemoveAll(root);
}

TEST(SystemHostTest, WritesAndReadsAFile) {
  ASSERT_OK_AND_ASSIGN(std::string root, syscalls::mkdtemp("/tmp/host.XXXXXX"));
  CiSystemHost host("/bin", root);
  std::string file = root + "/file";
  EXPECT_THAT(host.WriteFile(file, "old", OldText::kReplaced),
              ::absl_testing::IsOk());
  EXPECT_THAT(host.WriteFile(file, "a", OldText::kReplaced),
              ::absl_testing::IsOk());
  EXPECT_THAT(host.WriteFile(file, "b", OldText::kKept),
              ::absl_testing::IsOk());
  EXPECT_THAT(host.ReadFile(file), ::absl_testing::IsOkAndHolds("ab"));
  RemoveAll(root);
}

TEST(SystemHostTest, ADirectoryUnderAFileIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::string root, syscalls::mkdtemp("/tmp/host.XXXXXX"));
  CiSystemHost host("/bin", root);
  ASSERT_OK_AND_ASSIGN(std::string file, host.WriteTemporaryFile("x"));
  // Not EEXIST, which is no error for mkdir -p: the file is in the way, and
  // the error is the mkdir's, not that of the stat that follows it.
  EXPECT_THAT(host.MakeDirectories(absl::StrCat(file, "/below")),
              ::absl_testing::StatusIs(absl::StatusCode::kFailedPrecondition,
                                       HasSubstr("mkdir(")));
  RemoveAll(root);
}

TEST(SystemHostTest, AFileThatCannotBeWrittenIsRemoved) {
  ASSERT_OK_AND_ASSIGN(std::string root, syscalls::mkdtemp("/tmp/host.XXXXXX"));
  // One page of tmpfs, and the contents are larger.
  ASSERT_THAT(BackingMount("tmpfs", root, "tmpfs", 0, "size=4k"),
              ::absl_testing::IsOk());
  CiSystemHost host("/bin", root);
  EXPECT_THAT(host.WriteTemporaryFile(std::string(kTooLarge, 'x')),
              ::absl_testing::StatusIs(absl::StatusCode::kResourceExhausted));
  EXPECT_THAT(ListDirectory(root),
              ::absl_testing::IsOkAndHolds(::testing::IsEmpty()));
  EXPECT_THAT(BackingUmount2(root, 0), ::absl_testing::IsOk());
  RemoveAll(root);
}

TEST(SystemHostTest, TakesItsSettingsFromTheEnvironmentVariables) {
  CiVariables variables = {{"PATH", "/bin"},
                           {"TMPDIR", "/var/tmp"},
                           {"DCFS_CI_KVM", "1"},
                           {"DCFS_CI_EXECUTORS", "1"},
                           {"DCFS_CI_PROFILE", "p.json.gz"},
                           {"GITHUB_STEP_SUMMARY", "summary.md"}};
  CiEnvironment environment = CiEnvironmentFor(variables);
  EXPECT_TRUE(environment.kvm);
  EXPECT_TRUE(environment.executors);
  EXPECT_EQ(environment.profile, "p.json.gz");
  EXPECT_EQ(environment.summary, "summary.md");
  CiVariables bare = {{"DCFS_CI_KVM", "0"}, {"DCFS_CI_EXECUTORS", "0"}};
  EXPECT_FALSE(CiEnvironmentFor(bare).kvm);
  EXPECT_FALSE(CiEnvironmentFor(bare).executors);
  EXPECT_EQ(CiEnvironmentFor(bare).profile, "");
  EXPECT_FALSE(CiEnvironmentFor({}).kvm);
  EXPECT_FALSE(CiEnvironmentFor({}).executors);
  // The directory of the temporary files: TMPDIR, else /tmp.
  ASSERT_OK_AND_ASSIGN(std::string root, syscalls::mkdtemp("/tmp/host.XXXXXX"));
  CiVariables with_directory = {{"TMPDIR", root}};
  CiSystemHost host = CiHostFor(with_directory);
  ASSERT_OK_AND_ASSIGN(std::string made, host.WriteTemporaryFile("a"));
  EXPECT_THAT(made, ::testing::StartsWith(absl::StrCat(root, "/tmp.")));
  host.RemoveFile(made);
  CiSystemHost default_host = CiHostFor({});
  ASSERT_OK_AND_ASSIGN(std::string in_tmp,
                       default_host.WriteTemporaryFile("b"));
  EXPECT_THAT(in_tmp, ::testing::StartsWith("/tmp/tmp."));
  default_host.RemoveFile(in_tmp);
  RemoveAll(root);
}

TEST(SystemHostTest, GoesToTheWorkspaceItIsGiven) {
  ASSERT_OK_AND_ASSIGN(std::string root, syscalls::mkdtemp("/tmp/host.XXXXXX"));
  EXPECT_THAT(CiEnterWorkspace({}), ::absl_testing::IsOk());
  EXPECT_THAT(CiEnterWorkspace({{"BUILD_WORKSPACE_DIRECTORY", ""}}),
              ::absl_testing::IsOk());
  ASSERT_THAT(CiEnterWorkspace({{"BUILD_WORKSPACE_DIRECTORY", root}}),
              ::absl_testing::IsOk());
  EXPECT_THAT(syscalls::getcwd(), ::absl_testing::IsOkAndHolds(root));
  EXPECT_THAT(CiEnterWorkspace({{"BUILD_WORKSPACE_DIRECTORY", "/no/such"}}),
              ::absl_testing::StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(syscalls::chdir("/"), ::absl_testing::IsOk());
  RemoveAll(root);
}

}  // namespace
}  // namespace dcfs
