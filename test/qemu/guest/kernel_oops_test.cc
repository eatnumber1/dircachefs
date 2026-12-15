// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/kernel_oops.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::testonly {
namespace {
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

TEST(KernelOopsTest, EveryFailureMarkerMatches) {
  for (std::string_view line : {
           "BUG: kernel NULL pointer dereference",
           "Oops: 0000 [#1] SMP NOPTI",
           "kernel BUG at fs/ext4/inode.c:1234!",
           "[ 3.2] WARNING: CPU: 0 PID: 123 at fs/fuse/dir.c:99 f+0x10/0x20",
           "WARNING: at fs/fuse/dir.c:99 fuse_lookup+0x10/0x20",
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

TEST(StripLogLevelsTest, TakesOffEachLinesLevelPrefixOnly) {
  EXPECT_EQ(StripLogLevels("<6>[    1.0] a <b>\n<0>Oops\n<12>x\nplain\n<4>"),
            "[    1.0] a <b>\nOops\nx\nplain\n");
  EXPECT_EQ(StripLogLevels(""), "");
  EXPECT_EQ(StripLogLevels("<>no digits\n<6 no close\n"),
            "<>no digits\n<6 no close\n");
}

}  // namespace
}  // namespace dcfs::testonly
