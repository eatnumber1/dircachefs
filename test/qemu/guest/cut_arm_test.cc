// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of what a guest prints when it arms its target's power cut
// (guest/cut_arm.h), against kernel logs written here, and of the verdict
// of a cut boot that prints them (UmlVerdict::CutFailureReason): an out of
// memory kill or a kernel WARNING before the cut fails the boot, though its
// console (loglevel=3) never showed it.
#include "test/qemu/guest/cut_arm.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/cut_boot.h"
#include "test/qemu/test_environment_value.h"
#include "test/qemu/uml_verdict.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;

constexpr int kExitedCut = kUmlHostCutExitStatus << 8;
constexpr int kKilledByAbort = 6;

// The console of a cut boot whose test armed the cut over `kernel_log`.
std::string CutBootReason(const std::string &kernel_log) {
  UmlVerdict verdict;
  for (const std::string &line : CutArmLines(kernel_log)) verdict.Feed(line);
  verdict.Feed(absl::StrCat("Kernel panic - not syncing: ", kUmlDeadLinkPanic));
  return UmlBootFailureReason(verdict, kKilledByAbort, kExitedCut);
}

TEST(CutArmTest, AQuietKernelLogArmsTheCutAlone) {
  std::string log = "[    0.000000] Linux version 6.18\n[    1.0] uml: ok\n";
  EXPECT_THAT(CutArmLines(log), ElementsAre(std::string(kUmlCutArmedMarker)));
  EXPECT_THAT(CutBootReason(log), IsEmpty());
}

// The OOM killer's lines, as guest/init's mem_report prints them.
TEST(CutArmTest, AnOutOfMemoryKillBeforeTheCutFailsTheCutBoot) {
  std::string log =
      "[    2.1] hog invoked oom-killer: gfp_mask=0x140cca\n"
      "[    2.2] Out of memory: Killed process 42 (hog)\n";
  EXPECT_THAT(CutArmLines(log),
              ElementsAre("MEM-OOM: [    2.1] hog invoked oom-killer: "
                          "gfp_mask=0x140cca",
                          "MEM-OOM: [    2.2] Out of memory: Killed process "
                          "42 (hog)",
                          std::string(kUmlCutArmedMarker)));
  EXPECT_THAT(CutBootReason(log), HasSubstr("guest out of memory"));
}

// A WARNING, which the console hides, as kernel_oops prints it.
TEST(CutArmTest, AKernelWarningBeforeTheCutFailsTheCutBoot) {
  std::string log =
      "[    3.0] ------------[ cut here ]------------\n"
      "[    3.0] WARNING: CPU: 0 PID: 1 at fs/inode.c:1 iput+0x1/0x2\n";
  std::vector<std::string> lines = CutArmLines(log);
  ASSERT_THAT(lines, testing::Not(IsEmpty()));
  EXPECT_THAT(lines.front(), StartsWith("KERNEL-OOPS: "));
  EXPECT_EQ(lines.back(), kUmlCutArmedMarker);
  EXPECT_THAT(CutBootReason(log),
              HasSubstr("kernel failure in the guest: KERNEL-OOPS:"));
}

// The OOM pattern is guest/init's, word for word: its `grep -i -E '...'` in
// mem_report.
TEST(CutArmTest, TheOomPatternIsGuestInits) {
  std::string init_path = TestEnvironmentValue("GUEST_INIT");
  ASSERT_FALSE(init_path.empty())
      << "GUEST_INIT is not set (the BUILD sets it)";
  ASSERT_OK_AND_ASSIGN(std::string init, ReadFileToString(init_path));
  constexpr std::string_view kGrep = "dmesg 2>/dev/null | grep -i -E '";
  std::size_t at = init.find(kGrep);
  ASSERT_NE(at, std::string::npos) << "no OOM grep in guest/init";
  std::size_t from = at + kGrep.size();
  std::size_t to = init.find('\'', from);
  ASSERT_NE(to, std::string::npos);
  EXPECT_EQ(init.substr(from, to - from), kMemOomPattern);
}

}  // namespace
}  // namespace dcfs
