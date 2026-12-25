// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/kernel_oops.h"

#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

// A log of `count` lines "line 0" ... with `text` at line `at`.
std::string Log(int count, int at, const std::string &text) {
  std::vector<std::string> lines;
  lines.reserve(static_cast<size_t>(count));
  for (int i = 0; i < count; ++i) {
    lines.push_back(i == at ? text : absl::StrCat("line ", i));
  }
  return absl::StrCat(absl::StrJoin(lines, "\n"), "\n");
}

// kernel/panic.c, __warn, Linux 7.3.9: from 6.19 the line starts with the file
// and line, or with "at" and the function, and names the CPU and task at its
// end.
constexpr std::string_view kWarningWithFile =
    "[ 3.2] WARNING: fs/fuse/dir.c:99 at fuse_lookup+0x10/0x20 [fuse], "
    "CPU#0: kworker/0:1/5";

TEST(KernelOopsTest, EveryFailureMarkerMatches) {
  for (std::string_view line : std::initializer_list<std::string_view>{
           "BUG: kernel NULL pointer dereference",
           "Oops: 0000 [#1] SMP NOPTI",
           "kernel BUG at fs/ext4/inode.c:1234!",
           "[ 3.2] WARNING: CPU: 0 PID: 123 at fs/fuse/dir.c:99 f+0x10/0x20",
           "WARNING: at fs/fuse/dir.c:99 fuse_lookup+0x10/0x20",
           kWarningWithFile,
           "WARNING: at fuse_lookup+0x10/0x20, CPU#1: run/77",
           "[ 3.1] ------------[ cut here ]------------",
           "Call Trace:",
           "Kernel panic - not syncing: VFS",
           "general protection fault, probably for address 0xdead",
       }) {
    EXPECT_THAT(KernelOopsReport(absl::StrCat(line, "\n")),
                ElementsAre(absl::StrCat("KERNEL-OOPS: ", line),
                            absl::StrCat("KERNEL-LOG: ", line)))
        << line;
  }
}

TEST(KernelOopsTest, HardwareAdvisoriesDoNotMatch) {
  EXPECT_THAT(
      KernelOopsReport(
          "Speculative Return Stack Overflow: WARNING: See https://kernel.org/"
          "doc/html/latest/admin-guide/hw-vuln/srso.html for mitigation.\n"
          "Spectre V2 : WARNING: Unprivileged eBPF is enabled with eIBRS on\n"
          "RETBleed: WARNING: Spectre v2 mitigation leaves CPU vulnerable\n"
          "MDS: WARNING: Microcode update is needed\n"),
      IsEmpty());
}

TEST(KernelOopsTest, WarningLookalikesDoNotMatch) {
  EXPECT_THAT(
      KernelOopsReport(
          "WARNING: All log messages before absl::InitializeLog() is called "
          "are written to STDERR\n"
          "WARNING: fs/x.c:9 is skipped\n"
          "WARNING: CPU is busy\n"),
      IsEmpty());
}

TEST(KernelOopsTest, NoMatchGivesNoOutput) {
  EXPECT_THAT(KernelOopsReport(""), IsEmpty());
  EXPECT_THAT(KernelOopsReport(Log(100, -1, "")), IsEmpty());
}

TEST(KernelOopsTest, AtMostTwentyMatchesAreReported) {
  std::string log;
  constexpr int kLines = 30;
  for (int i = 0; i < kLines; ++i) {
    absl::StrAppend(&log, "Call Trace: ", i, "\n");
  }
  std::vector<std::string> report = KernelOopsReport(log);
  int oopses = 0;
  for (const std::string &line : report) {
    if (line.starts_with("KERNEL-OOPS: ")) {
      ++oopses;
    }
  }
  EXPECT_EQ(oopses, 20);
  EXPECT_EQ(report[19], "KERNEL-OOPS: Call Trace: 19");
  // The context is of the first match: 0 to 40, clamped to the 30 lines.
  EXPECT_EQ(report.size(), 20u + 30u);
}

TEST(KernelOopsTest, ContextIsTwentyBeforeAndFortyAfterTheFirstMatch) {
  constexpr int kLines = 200;
  constexpr int kMatchAt = 100;
  std::vector<std::string> report =
      KernelOopsReport(Log(kLines, kMatchAt, "Call Trace:"));
  ASSERT_EQ(report.size(), 1u + 61u);
  EXPECT_EQ(report[0], "KERNEL-OOPS: Call Trace:");
  EXPECT_EQ(report[1], "KERNEL-LOG: line 80");
  EXPECT_EQ(report[21], "KERNEL-LOG: Call Trace:");
  EXPECT_EQ(report.back(), "KERNEL-LOG: line 140");
}

TEST(KernelOopsTest, ContextIsClampedAtTheStartOfTheLog) {
  constexpr int kLines = 100;
  constexpr int kMatchAt = 5;
  constexpr int kLastLine = 45;  // the match and forty lines after it
  std::vector<std::string> report =
      KernelOopsReport(Log(kLines, kMatchAt, "Oops"));
  std::vector<std::string> expected = {"KERNEL-OOPS: Oops"};
  for (int i = 0; i <= kLastLine; ++i) {
    expected.push_back(i == kMatchAt ? "KERNEL-LOG: Oops"
                                     : absl::StrCat("KERNEL-LOG: line ", i));
  }
  EXPECT_EQ(report, expected);
}

TEST(KernelOopsTest, ContextIsClampedAtTheEndOfTheLog) {
  constexpr int kLines = 100;
  constexpr int kMatchAt = 95;
  std::vector<std::string> report =
      KernelOopsReport(Log(kLines, kMatchAt, "Oops"));
  ASSERT_EQ(report.size(), 1u + 25u);
  EXPECT_EQ(report[1], "KERNEL-LOG: line 75");
  EXPECT_EQ(report.back(), "KERNEL-LOG: line 99");
}

TEST(KernelOopsTest, ContextIsAroundTheFirstMatchNotALaterOne) {
  constexpr int kLines = 300;
  constexpr int kMatchAt = 50;
  std::string log = Log(kLines, kMatchAt, "Oops");
  log += "Call Trace:\n";
  std::vector<std::string> report = KernelOopsReport(log);
  EXPECT_THAT(report[0], "KERNEL-OOPS: Oops");
  EXPECT_THAT(report[1], "KERNEL-OOPS: Call Trace:");
  EXPECT_EQ(report[2], "KERNEL-LOG: line 30");
  EXPECT_EQ(report.back(), "KERNEL-LOG: line 90");
}

TEST(KernelOopsTest, ALogWithoutATrailingNewlineKeepsItsLastLine) {
  EXPECT_THAT(
      KernelOopsReport("a\nOops"),
      ElementsAre("KERNEL-OOPS: Oops", "KERNEL-LOG: a", "KERNEL-LOG: Oops"));
}

// The block mm/page_alloc.c's warn_alloc prints for a failed GFP_ATOMIC
// order-1 allocation under virtio-blk's virtqueue_add (captured from a
// failing xfstests_11_test_btrfs run, 6.18.68): the header, the dump_stack
// header lines, the trace, then show_mem's lines.
constexpr std::string_view kAllocFailure[] = {
    "w: page allocation failure: order:1, mode:0x40820(GFP_ATOMIC|__GFP_COMP)",
    "CPU: 0 UID: 0 PID: 1427 Comm: kworker/u4:8 Not tainted 6.18.68 #1 NONE",
    "Workqueue: writeback wb_workfn (flush-254:32)",
    "Call Trace:",
    " <TASK>",
    " ? dump_stack_lvl+0x5e/0x80",
    " ? warn_alloc+0xda/0xf0",
    " ? virtqueue_add+0x29c/0xc70",
    " ? ret_from_fork+0x86/0x100",
    " </TASK>",
};
constexpr std::string_view kAfterAllocFailure[] = {
    "Mem-Info:",
    "active_anon:1 inactive_anon:2 isolated_anon:0",
};

std::string AllocFailureLog(std::string_view prefix = "") {
  std::string log = "line before\n";
  for (std::string_view line : kAllocFailure) {
    absl::StrAppend(&log, prefix, line, "\n");
  }
  for (std::string_view line : kAfterAllocFailure) {
    absl::StrAppend(&log, line, "\n");
  }
  return log;
}

// The advisory lines carry no timestamp and no space after the colon: the
// host's KERNEL_FAIL_RE (scripts/run-qemu.sh) takes "Call Trace:" at the start
// of a line, after a space or after the "]" of a timestamp.
std::vector<std::string> AdvisoryLines() {
  std::vector<std::string> lines;
  for (std::string_view line : kAllocFailure) {
    lines.push_back(absl::StrCat("KERNEL-ADVISORY:", line));
  }
  return lines;
}

// run-qemu.sh's KERNEL_FAIL_RE: "^KERNEL-OOPS:" or one of the failure words at
// the start of the line or after "]" or a space.
bool MatchesHostFailurePattern(std::string_view line) {
  if (line.starts_with("KERNEL-OOPS:")) return true;
  for (std::string_view word :
       {"BUG:", "Oops:", "Oops ", "kernel BUG at",
        "WARNING: CPU:", "Call Trace:", "Kernel panic"}) {
    for (std::size_t at = line.find(word); at != std::string_view::npos;
         at = line.find(word, at + 1)) {
      if (at == 0 || line[at - 1] == ']' || line[at - 1] == ' ') return true;
    }
  }
  return false;
}

TEST(KernelOopsTest, AnAllocationFailureTraceIsAnAdvisoryNotAFailure) {
  EXPECT_EQ(KernelOopsReport(AllocFailureLog()), AdvisoryLines());
}

TEST(KernelOopsTest, AnAllocationFailureWithTimestampsIsAnAdvisoryToo) {
  EXPECT_EQ(KernelOopsReport(AllocFailureLog("[  204.1] ")), AdvisoryLines());
}

TEST(KernelOopsTest, AnAdvisoryLineNeverMatchesTheHostsFailurePattern) {
  for (std::string_view prefix : {"", "[  204.1] "}) {
    std::vector<std::string> report = KernelOopsReport(AllocFailureLog(prefix));
    EXPECT_FALSE(report.empty());
    for (const std::string &line : report) {
      EXPECT_FALSE(MatchesHostFailurePattern(line)) << line;
    }
  }
}

// A header, `between` lines of dump_stack's header, then the trace's marker.
std::string TraceAfter(std::size_t between) {
  std::string log =
      "kworker: page allocation failure: order:1, mode:0x40820(GFP_ATOMIC)\n";
  for (std::size_t i = 0; i < between; ++i) {
    absl::StrAppend(&log, "CPU: ", i, "\n");
  }
  return absl::StrCat(log, "Call Trace:\n <TASK>\n </TASK>\n");
}

TEST(KernelOopsTest, TheTraceMayFollowTheHeaderByTheMaximumOfLines) {
  std::vector<std::string> report =
      KernelOopsReport(TraceAfter(kMaxLinesBeforeTrace));
  EXPECT_THAT(report, Contains("KERNEL-ADVISORY:Call Trace:"));
  for (const std::string &line : report) {
    EXPECT_FALSE(line.starts_with("KERNEL-OOPS:")) << line;
  }
}

TEST(KernelOopsTest, ATraceOneLineFartherFromTheHeaderIsNoAdvisory) {
  EXPECT_THAT(KernelOopsReport(TraceAfter(kMaxLinesBeforeTrace + 1)),
              Contains("KERNEL-OOPS: Call Trace:"));
}

TEST(KernelOopsTest, AtMostTheMaximumOfAdvisoryLinesArePrinted) {
  // Two blocks of a header, "Call Trace:" and the frames: together a few
  // lines more than the maximum.
  constexpr std::size_t kBlocks = 2;
  constexpr std::size_t kFramesMore = 10;
  std::string log;
  for (std::size_t block = 0; block < kBlocks; ++block) {
    absl::StrAppend(&log,
                    "kworker: page allocation failure: order:1, "
                    "mode:0x40820(GFP_ATOMIC)\nCall Trace:\n");
    for (std::size_t i = 0; i < (kMaxAdvisoryLines / kBlocks) + kFramesMore;
         ++i) {
      absl::StrAppend(&log, " ? frame ", i, "\n");
    }
    absl::StrAppend(&log, "Mem-Info:\n");
  }
  std::vector<std::string> report = KernelOopsReport(log);
  EXPECT_EQ(report.size(), kMaxAdvisoryLines);
  for (const std::string &line : report) {
    EXPECT_TRUE(line.starts_with("KERNEL-ADVISORY:")) << line;
  }
}

TEST(KernelOopsTest, AWarningInsideAnAllocationFailureBlockStillFails) {
  std::string log = "line before\n";
  for (std::string_view line : kAllocFailure) {
    absl::StrAppend(&log, line, "\n");
    if (line.starts_with("Workqueue")) {
      absl::StrAppend(&log, "WARNING: CPU: 0 PID: 1 at mm/x.c:1 f+0x1/0x2\n");
    }
  }
  std::vector<std::string> report = KernelOopsReport(log);
  ASSERT_FALSE(report.empty());
  EXPECT_EQ(report[0],
            "KERNEL-OOPS: WARNING: CPU: 0 PID: 1 at mm/x.c:1 f+0x1/0x2");
}

TEST(KernelOopsTest, ABugInsideAnAllocationFailureTraceStillFails) {
  std::string log = AllocFailureLog();
  absl::StrReplaceAll({{" ? warn_alloc+0xda/0xf0\n",
                        " ? warn_alloc+0xda/0xf0\nBUG: unable to handle\n"}},
                      &log);
  EXPECT_EQ(KernelOopsReport(log)[0], "KERNEL-OOPS: BUG: unable to handle");
}

TEST(KernelOopsTest, ABareCallTraceStillFails) {
  EXPECT_THAT(KernelOopsReport("a\nCall Trace:\n <TASK>\n </TASK>\n"),
              Contains("KERNEL-OOPS: Call Trace:"));
}

// The kernel's dump of its tasks as the ring buffer has it, with more traces
// than a report holds, and `inside` between two of its tasks.
std::string StateDumpLog(std::string_view inside) {
  constexpr int kTasks = 25;
  std::string log = "[ 18.1] sysrq: Show State\n";
  for (int task = 0; task < kTasks; ++task) {
    if (task == 1) absl::StrAppend(&log, inside);
    absl::StrAppend(&log, "[ 18.2] task:t", task,
                    " state:S\n[ 18.2] Call Trace:\n[ 18.2]  <TASK>\n");
  }
  return absl::StrCat(log,
                      "[ 18.9] Showing busy workqueues and worker pools:\n");
}

// The host asks a guest near its limit for the dump, and the guest may still
// finish: the dump's own traces are no failure of its kernel.
TEST(KernelOopsTest, TheTracesOfADumpOfTheTasksAreNoFailure) {
  EXPECT_THAT(KernelOopsReport(StateDumpLog("")), IsEmpty());
}

// Nor do they use up the lines a report holds.
TEST(KernelOopsTest, AFailureAfterOrInsideADumpOfTheTasksIsReported) {
  EXPECT_THAT(
      KernelOopsReport(absl::StrCat(StateDumpLog(""), "Oops: 0000 [#1]\n")),
      Contains("KERNEL-OOPS: Oops: 0000 [#1]"));
  EXPECT_THAT(KernelOopsReport(StateDumpLog("BUG: unable to handle\n")),
              Contains("KERNEL-OOPS: BUG: unable to handle"));
}

TEST(KernelOopsTest, ACallTraceAfterTheAllocationFailureBlockEndedFails) {
  std::string log = AllocFailureLog();
  absl::StrAppend(&log, "Call Trace:\n <TASK>\n");
  EXPECT_THAT(KernelOopsReport(log), Contains("KERNEL-OOPS: Call Trace:"));
}

TEST(KernelOopsTest, ANoFailAllocationFailureStillFails) {
  std::string log = AllocFailureLog();
  absl::StrReplaceAll(
      {{"(GFP_ATOMIC|__GFP_COMP)", "(GFP_KERNEL|__GFP_NOFAIL|__GFP_COMP)"}},
      &log);
  EXPECT_THAT(KernelOopsReport(log), Contains("KERNEL-OOPS: Call Trace:"));
}

TEST(KernelOopsTest, ARealFailureNextToAnAdvisoryIsReportedWithBoth) {
  std::string log = AllocFailureLog();
  absl::StrAppend(&log, "Oops: 0000 [#1] SMP\n");
  std::vector<std::string> report = KernelOopsReport(log);
  EXPECT_EQ(report[0], "KERNEL-OOPS: Oops: 0000 [#1] SMP");
  EXPECT_THAT(report, Contains("KERNEL-ADVISORY:Call Trace:"));
}

TEST(StripLogLevelsTest, TakesOffEachLinesLevelPrefixOnly) {
  EXPECT_EQ(StripLogLevels("<6>[    1.0] a <b>\n<0>Oops\n<12>x\nplain\n<4>"),
            "[    1.0] a <b>\nOops\nx\nplain\n");
  EXPECT_EQ(StripLogLevels(""), "");
  EXPECT_EQ(StripLogLevels("<>no digits\n<6 no close\n"),
            "<>no digits\n<6 no close\n");
}

}  // namespace
}  // namespace dcfs
