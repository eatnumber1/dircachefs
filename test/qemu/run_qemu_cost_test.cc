// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What scripts/run-qemu.sh says a run cost: the CPU time and the counts of the
// disks and the daemon are reports, whatever they are, never a verdict
// (docs/rules/style/load-agnostic-tests.md, deciding-measures.md); what the
// host's own load took of the run is a mark beside the verdict.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "test/qemu/run_qemu_calls.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ContainsRegex;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr std::string_view kDiskCounts =
    "reads=50 writes=7 sectors_read=400 sectors_written=900 flushes=30 "
    "dcfs_reads=752 dcfs_writes=10 dcfs_read_bytes=4096 dcfs_write_bytes=0";
constexpr std::string_view kDaemonCounts =
    "COST-DAEMON daemon_steps=40 daemon_transactions=6 "
    "daemon_durable_transactions=3 daemon_backing_calls=20 "
    "daemon_requests_LOOKUP=12\n";
constexpr std::string_view kStarved = "load-starved";

class RunQemuCostTest : public RunQemuCalls {
 protected:
  // The host has KVM, and its pressure does not move unless LoadHost says so.
  void SetUp() override {
    RunQemuCalls::SetUp();
    LoadHost(absl::ZeroDuration());
    Write("kvm", "");
    environment_ = environment_.With("DCFS_KVM_DEVICE", Path("kvm"));
  }

  // A guest that passed after `cost` (its COST lines). The console ends its
  // lines with a carriage return, which the serial log keeps.
  Outcome Guest(std::string_view cost,
                const std::vector<std::string> &options = {}) {
    return Run({.options = options,
                .unit = true,
                .console = absl::StrReplaceAll(
                    absl::StrCat("TEST first PASS\n", cost, kMemLine,
                                 "DCFS-TEST-EXIT=0\n"),
                    {{"\n", "\r\n"}})});
  }

  // The same, which must pass whatever `cost` says; its output.
  std::string Reported(std::string_view cost,
                       const std::vector<std::string> &options = {}) {
    Outcome outcome = Guest(cost, options);
    EXPECT_TRUE(outcome.passed) << outcome.output;
    return outcome.output;
  }
};

TEST_F(RunQemuCostTest, AnyCpuTimeIsReported) {
  EXPECT_THAT(Reported("COST cpu_us=99000000\n"),
              AllOf(HasSubstr("dcfs CPU 99.000 s (reported, not held)"),
                    Not(HasSubstr(kStarved))));
  EXPECT_THAT(Reported(absl::StrCat("COST cpu_us=800001 ", kDiskCounts,
                                    "\nCOST-DAEMON daemon_steps=51\n")),
              HasSubstr("dcfs CPU 0.800 s (reported, not held)"));
}

TEST_F(RunQemuCostTest, EveryKindOfRunReportsItsCpu) {
  constexpr std::string_view kCost = "COST cpu_us=9999999\n";
  constexpr std::string_view kReport = "dcfs CPU 10.000 s (reported, not held)";
  for (std::string_view word :
       {"dcfs_sanitizer=asan", "dcfs_sanitizer=ubsan", "dcfs_cov=/dev/vdz"}) {
    EXPECT_THAT(Reported(kCost, {"--cmdline", std::string(word)}),
                HasSubstr(kReport))
        << word;
  }
  for (std::string_view knob : {"DCFS_NOISY", "DCFS_FORCE_TCG"}) {
    environment_ = environment_.With(knob, "1");
    std::string output = Reported(kCost);
    EXPECT_THAT(output, HasSubstr(kReport)) << knob;
    EXPECT_EQ(absl::StrContains(output, "using tcg"), knob == "DCFS_FORCE_TCG");
    environment_ = environment_.Without(knob);
  }
}

TEST_F(RunQemuCostTest, TheDisksAndTheDaemonsCountsAreReported) {
  std::string output = Reported(
      absl::StrCat("COST cpu_us=400000 ", kDiskCounts, "\n", kDaemonCounts));
  // Whole lines: the console's carriage return is not printed with the last
  // count.
  EXPECT_THAT(
      output,
      HasSubstr("\nrun-qemu.sh: cost: disk I/O (reported, not held) 50 reads, "
                "7 writes, 400 sectors read, 900 sectors written, 30 flushes; "
                "dcfs caused 752 reads (4096 bytes), 10 writes (0 bytes)\n"));
  EXPECT_THAT(
      output,
      HasSubstr("\nrun-qemu.sh: cost: daemon (reported, not held) 40 SQLite "
                "steps, 6 transactions (3 durable), 20 backing calls\n"));
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    if (absl::StartsWith(line, "run-qemu.sh: cost:")) {
      EXPECT_THAT(line, Not(HasSubstr("\r")));
    }
  }
}

// They move with what the kernel had cached and when the counters were read.
TEST_F(RunQemuCostTest, NoCountFailsARun) {
  EXPECT_THAT(
      Reported("COST cpu_us=400000 reads=5000 writes=700 sectors_read=40000 "
               "sectors_written=90000 flushes=3000 dcfs_reads=75200 "
               "dcfs_writes=1000 dcfs_read_bytes=409600 "
               "dcfs_write_bytes=409600\nCOST-DAEMON daemon_steps=0 "
               "daemon_transactions=0 daemon_durable_transactions=0 "
               "daemon_backing_calls=0\n"),
      HasSubstr("disk I/O (reported, not held) 5000 reads, 700 writes"));
  EXPECT_THAT(Reported("COST cpu_us=400000\n"),
              Not(ContainsRegex("run-qemu.sh: cost: (disk I/O|daemon)")));
  environment_ = environment_.With("DCFS_NOISY", "1");
  std::string noisy =
      Reported("COST cpu_us=1 reads=99999\nCOST-DAEMON daemon_steps=99999\n");
  EXPECT_THAT(noisy,
              HasSubstr("daemon (reported, not held) 99999 SQLite steps"));
  // What the shell's own test of a value that is no number prints.
  EXPECT_THAT(noisy, Not(HasSubstr("[:")));
}

// "?" is a disk the counters did not find: a measurement that failed.
TEST_F(RunQemuCostTest, DiskCountsThatWereNotMeasuredFail) {
  Outcome outcome = Guest(
      "COST cpu_us=1 reads=? writes=? sectors_read=? sectors_written=? "
      "flushes=?\n");
  EXPECT_FALSE(outcome.passed) << outcome.output;
  EXPECT_THAT(outcome.output,
              HasSubstr("== RESULT: FAIL (disk counts not measured"));
}

TEST_F(RunQemuCostTest, UnreadableCounterFilesDoNotFail) {
  Reported(absl::StrCat("COST cpu_us=1 ", kDiskCounts,
                        "\nCOST-DAEMON-FILES n=2\nCOST-DAEMON daemon_steps=3\n"
                        "COST-DAEMON-UNREADABLE file=daemon.2\n"));
  Reported(absl::StrCat("COST cpu_us=1 ", kDiskCounts,
                        "\nCOST-DAEMON-FILES n=1\nCOST-DAEMON\n"
                        "COST-DAEMON-UNREADABLE file=daemon.1\n"));
}

TEST_F(RunQemuCostTest, TheLastDaemonLineIsTheReport) {
  EXPECT_THAT(
      Reported(
          absl::StrCat("COST cpu_us=1 ", kDiskCounts,
                       "\nCOST-DAEMON daemon_steps=1 daemon_transactions=1 "
                       "daemon_durable_transactions=0 daemon_backing_calls=1\n"
                       "COST-DAEMON daemon_requests_LOOKUP=9\n"
                       "COST-DAEMON daemon_steps=7 daemon_transactions=2 "
                       "daemon_durable_transactions=0 daemon_backing_calls=3\n"
                       "COST-DAEMON daemon_requests_LOOKUP=10\n")),
      HasSubstr("daemon (reported, not held) 7 SQLite steps, 2 transactions "
                "(0 durable), 3 backing calls\n"));
}

// A run is marked when the host's tasks waited for a CPU for a fifth of its
// wall time or more (10 s here): a diagnostic, which changes no verdict.
TEST_F(RunQemuCostTest, ARunTheHostStarvedIsMarked) {
  constexpr absl::Duration kWaited = absl::Seconds(3);
  LoadHost(kWaited);
  std::string output = Reported("COST cpu_us=800001\n");
  EXPECT_THAT(output,
              ContainsRegex("run-qemu.sh: time: guest wall 10.0 s, .*host CPU "
                            "pressure 3.0 s \\(30% of the wall\\)"));
  EXPECT_THAT(output, HasSubstr("\nrun-qemu.sh: load-starved: "));
  EXPECT_THAT(output,
              ContainsRegex("\n== RESULT: PASS .*\\[load-starved\\] =="));
  EXPECT_THAT(output, HasSubstr("dcfs CPU 0.800 s (reported, not held)"));
}

TEST_F(RunQemuCostTest, TheMarkStartsAtAFifthOfTheWallTime) {
  constexpr absl::Duration kBelow = absl::Milliseconds(1900);
  constexpr absl::Duration kAt = absl::Seconds(2);
  LoadHost(kBelow);
  EXPECT_THAT(Reported("COST cpu_us=1\n"),
              AllOf(HasSubstr("(19% of the wall)"), Not(HasSubstr(kStarved))));
  LoadHost(kAt);
  EXPECT_THAT(Reported("COST cpu_us=1\n"),
              ContainsRegex("\n== RESULT: PASS .*\\[load-starved\\] =="));
}

// A guest killed by its limit prints no MEM line, and is marked all the same.
TEST_F(RunQemuCostTest, AFailedRunIsMarkedToo) {
  constexpr absl::Duration kWaited = absl::Seconds(9);
  LoadHost(kWaited);
  Outcome outcome =
      Run({.unit = true, .console = "TEST first FAIL (x)\nDCFS-TEST-EXIT=1\n"});
  EXPECT_FALSE(outcome.passed) << outcome.output;
  EXPECT_THAT(outcome.output, HasSubstr("no MEM line"));
  EXPECT_THAT(outcome.output, ContainsRegex("\n== RESULT: FAIL \\(see .*\\) "
                                            "\\[load-starved\\] =="));
}

TEST_F(RunQemuCostTest, AHostWithoutPressureInformationSaysSo) {
  environment_ = environment_.With("DCFS_PRESSURE_FILE", Path("absent"));
  EXPECT_THAT(Reported("COST cpu_us=1\n"),
              AllOf(HasSubstr("host CPU pressure not available"),
                    Not(HasSubstr(kStarved))));
}

// DCFS_PIN_NON_SMT=1 pins QEMU to one logical CPU of each core. A stand-in for
// taskset(1) notes what is asked for, and the CPUs are two pairs of threads,
// whatever the host has.
class RunQemuPinningTest : public RunQemuCostTest {
 protected:
  void SetUp() override {
    RunQemuCostTest::SetUp();
    RemoveAll(Path("cpus"));
    ASSERT_TRUE(MakeDirectory(Path("cpus")).ok());
    for (const auto &[cpu, siblings] :
         {std::pair<std::string_view, std::string_view>{"cpu0", "0-1\n"},
          {"cpu1", "0-1\n"},
          {"cpu2", "2-3\n"},
          {"cpu3", "2-3\n"}}) {
      std::string directory = absl::StrCat("cpus/", cpu);
      ASSERT_TRUE(MakeDirectory(Path(directory)).ok());
      ASSERT_TRUE(
          MakeDirectory(Path(absl::StrCat(directory, "/topology"))).ok());
      Write(absl::StrCat(directory, "/topology/thread_siblings_list"),
            siblings);
    }
    environment_ = environment_.With("DCFS_TASKSET", Path("bin/taskset"))
                       .With("DCFS_CPU_SYSFS", Path("cpus"))
                       .With("TASKSET_ARGS", Path("taskset.args"));
  }
  bool AskedForTaskset() const { return FileSize(Path("taskset.args")).ok(); }
  void Pin(std::string_view value) {
    environment_ = environment_.With("DCFS_PIN_NON_SMT", value);
  }
};

TEST_F(RunQemuPinningTest, ItIsOffUnlessAskedFor) {
  constexpr std::string_view kUnpinned = "run-qemu.sh: CPU affinity: unpinned";
  Reported("COST cpu_us=400000\n");
  EXPECT_THAT(SerialLog(), HasSubstr(kUnpinned));
  Pin("0");
  Reported("COST cpu_us=400000\n");
  EXPECT_THAT(SerialLog(), HasSubstr(kUnpinned));
  EXPECT_FALSE(AskedForTaskset());
}

TEST_F(RunQemuPinningTest, TheLogNamesTheCpusAskedFor) {
  Pin("1");
  Reported("COST cpu_us=400000\n");
  std::string cpus;
  ASSERT_TRUE(RE2::PartialMatch(SerialLog(), R"((?m) cores \((.*)\)$)", &cpus))
      << SerialLog();
  EXPECT_EQ(Contents("taskset.args"), absl::StrCat("-c ", cpus, "\n"));
}

TEST_F(RunQemuPinningTest, ItTakesOneCpuOfEachPairOfThreads) {
  Pin("1");
  Reported("COST cpu_us=400000\n");
  EXPECT_EQ(Contents("taskset.args"), "-c 0,2\n");
}

}  // namespace
}  // namespace dcfs
