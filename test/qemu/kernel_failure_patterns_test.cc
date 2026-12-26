// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The kernel's warning lines in both of the forms kernel/panic.c's __warn
// prints (Linux 6.12.122 and 7.3.9), against the places that name them:
// run-qemu.sh's KERNEL_FAIL_RE and KERNEL_OOPS_ONLY, pressure_probe_test's
// copy of the first, the btrfs_destroy_inode patterns of guest/fault_recover.sh
// and tools/kernel_bugs/btrfs_failed_inode_read/reproduce.sh, and the C++
// StartsWithKernelWarning that kernel_oops and uml_verdict use. The patterns
// are read from the files, so a change to one that this test does not see
// fails it.
#include <cstddef>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "test/qemu/kernel_warning.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

// The file `path` of the repository, as the runfiles of the test hold it ("" if
// it cannot be read, which fails the test).
std::string ReadRepoFile(std::string_view path) {
  absl::StatusOr<std::string> text = ReadFileToString(
      absl::StrCat(TestEnvironmentValue("TEST_SRCDIR"), "/_main/", path));
  EXPECT_TRUE(text.ok()) << path << ": " << text.status();
  return text.ok() ? *text : "";
}

// The text of `text` between `open` (after its first occurrence) and the next
// `close`.
std::string Between(std::string_view text, std::string_view open,
                    std::string_view close) {
  size_t at = text.find(open);
  EXPECT_NE(at, std::string_view::npos) << open;
  if (at == std::string_view::npos) return "";
  text.remove_prefix(at + open.size());
  size_t end = text.find(close);
  EXPECT_NE(end, std::string_view::npos) << open;
  return std::string(text.substr(0, end));
}

// The warning lines the kernel prints: the formats of kernel/panic.c's __warn
// with a function that has a module, one that has none, and the two forms
// without a file. The first two are those of Linux 6.12.122 (and to 6.18), the
// last two those of 7.3.9.
constexpr std::string_view kBtrfsOld =
    "WARNING: CPU: 1 PID: 7 at fs/btrfs/inode.c:8047 "
    "btrfs_destroy_inode+0x224/0x290 [btrfs]";
constexpr std::string_view kBtrfsNew =
    "WARNING: fs/btrfs/inode.c:8047 at btrfs_destroy_inode+0x224/0x290 "
    "[btrfs], CPU#1: run/7";
constexpr std::string_view kOtherOld =
    "WARNING: CPU: 0 PID: 5 at fs/fuse/dir.c:99 fuse_lookup+0x10/0x20";
constexpr std::string_view kOtherNew =
    "WARNING: fs/fuse/dir.c:99 at fuse_lookup+0x10/0x20 [fuse], CPU#0: "
    "kworker/0:1/5";
constexpr std::string_view kNoFileOld =
    "WARNING: CPU: 0 PID: 5 at fuse_lookup+0x10/0x20";
constexpr std::string_view kNoFileNew =
    "WARNING: at fuse_lookup+0x10/0x20, CPU#0: kworker/0:1/5";
// Lines that are no warning of the kernel.
constexpr std::string_view kAbsl =
    "WARNING: All log messages before absl::InitializeLog() is called are "
    "written to STDERR";
constexpr std::string_view kSrso =
    "Speculative Return Stack Overflow: WARNING: See https://kernel.org/doc/"
    "html/latest/admin-guide/hw-vuln/srso.html for mitigation.";
constexpr std::string_view kNotWarnings[] = {
    kAbsl,
    kSrso,
    "Spectre V2 : WARNING: Unprivileged eBPF is enabled with eIBRS on",
    "RETBleed: WARNING: Spectre v2 mitigation leaves CPU vulnerable",
    "MDS: WARNING: Microcode update is needed",
    "WARNING: at least one file was skipped",
    "WARNING: fs/x.c:9 is skipped",
    "WARNING: CPU is busy",
    "TEST bug-reports PASS",
    "NOWARNING: at fuse_lookup+0x10/0x20, CPU#0: kworker/0:1/5",
};
constexpr std::string_view kStamps[] = {"", "[    3.2] ", "[12345.678901] "};
// The marker of a line that guest/init copies out of the kernel log, which
// KERNEL_FAIL_RE fails on whatever follows it.
constexpr std::string_view kMarkers[] = {"KERNEL-OOPS: [    3.2] ",
                                         "KERNEL-LOG: [   13.3] "};

class KernelFailurePatternsTest : public testing::Test {
 protected:
  void SetUp() override {
    script_ = ReadRepoFile("test/qemu/scripts/run-qemu.sh");
    fail_ = std::make_unique<RE2>(Between(script_, "KERNEL_FAIL_RE='", "'"));
    oops_only_ =
        std::make_unique<RE2>(Between(script_, "KERNEL_OOPS_ONLY='", "'"));
    ASSERT_TRUE(fail_->ok()) << fail_->error();
    ASSERT_TRUE(oops_only_->ok()) << oops_only_->error();
  }

  std::string script_;
  std::unique_ptr<RE2> fail_;
  std::unique_ptr<RE2> oops_only_;
};

TEST_F(KernelFailurePatternsTest, EveryWarningFormFailsARunAtAnyTimestamp) {
  for (std::string_view warning :
       {kBtrfsOld, kBtrfsNew, kOtherOld, kOtherNew, kNoFileOld, kNoFileNew}) {
    for (std::string_view stamp : kStamps) {
      std::string line = absl::StrCat(stamp, warning);
      EXPECT_TRUE(RE2::PartialMatch(line, *fail_)) << line;
      EXPECT_TRUE(
          RE2::PartialMatch(absl::StrCat("KERNEL-OOPS: ", line), *fail_))
          << line;
      EXPECT_TRUE(StartsWithKernelWarning(warning)) << warning;
    }
  }
}

TEST_F(KernelFailurePatternsTest, WordsThatAreNoWarningDoNotFailARun) {
  for (std::string_view line : kNotWarnings) {
    for (std::string_view stamp : kStamps) {
      EXPECT_FALSE(RE2::PartialMatch(absl::StrCat(stamp, line), *fail_))
          << line;
    }
    EXPECT_FALSE(StartsWithKernelWarning(line)) << line;
  }
}

TEST_F(KernelFailurePatternsTest,
       OnlyTheBtrfsInodeWarningIsToleratedInBothForms) {
  for (std::string_view marker : kMarkers) {
    for (std::string_view btrfs : {kBtrfsOld, kBtrfsNew}) {
      std::string line = absl::StrCat(marker, btrfs);
      EXPECT_TRUE(RE2::PartialMatch(line, *fail_)) << line;
      EXPECT_TRUE(RE2::PartialMatch(line, *oops_only_)) << line;
    }
    for (std::string_view other :
         {kOtherOld, kOtherNew, kNoFileOld, kNoFileNew}) {
      EXPECT_FALSE(RE2::PartialMatch(absl::StrCat(marker, other), *oops_only_))
          << other;
    }
  }
  for (std::string_view stamp : kStamps) {
    EXPECT_TRUE(RE2::PartialMatch(absl::StrCat(stamp, kBtrfsOld), *oops_only_));
    EXPECT_TRUE(RE2::PartialMatch(absl::StrCat(stamp, kBtrfsNew), *oops_only_));
    for (std::string_view other :
         {kOtherOld, kOtherNew, kNoFileOld, kNoFileNew}) {
      EXPECT_FALSE(RE2::PartialMatch(absl::StrCat(stamp, other), *oops_only_))
          << other;
    }
  }
  // The same function in another file, or another function of this file, is
  // not the known bug.
  for (std::string_view other :
       {"WARNING: fs/btrfs/other.c:8047 at btrfs_destroy_inode+0x1/0x2, "
        "CPU#1: run/7",
        "WARNING: fs/btrfs/inode.c:8047 at btrfs_evict_inode+0x1/0x2, "
        "CPU#1: run/7",
        "WARNING: CPU: 1 PID: 7 at fs/btrfs/inode.c:8047 "
        "btrfs_evict_inode+0x1/0x2"}) {
    EXPECT_FALSE(RE2::PartialMatch(other, *oops_only_)) << other;
  }
}

TEST_F(KernelFailurePatternsTest,
       TheDmesgGrepsOfTheBtrfsWarningFindItInBothForms) {
  // The scripts that look for the warning in dmesg(1) say "a WARNING that
  // names btrfs_destroy_inode", which both forms do (the first form says it
  // after the file, the second after "at").
  constexpr std::string_view pattern = "WARNING: .*btrfs_destroy_inode";
  RE2 re(pattern);
  ASSERT_TRUE(re.ok()) << re.error();
  for (std::string_view stamp : kStamps) {
    EXPECT_TRUE(RE2::PartialMatch(absl::StrCat(stamp, kBtrfsOld), re));
    EXPECT_TRUE(RE2::PartialMatch(absl::StrCat(stamp, kBtrfsNew), re));
    for (std::string_view other :
         {kOtherOld, kOtherNew, kNoFileOld, kNoFileNew}) {
      EXPECT_FALSE(RE2::PartialMatch(absl::StrCat(stamp, other), re)) << other;
    }
  }
  for (std::string_view file :
       {"test/qemu/guest/fault_recover.sh",
        "tools/kernel_bugs/btrfs_failed_inode_read/reproduce.sh"}) {
    std::string text = ReadRepoFile(file);
    int searches = 0;
    for (std::string_view line : absl::StrSplit(text, '\n')) {
      if (!absl::StrContains(line, "btrfs_destroy_inode")) continue;
      std::string_view code = absl::StripLeadingAsciiWhitespace(line);
      // The lines that search the log, not the comments or the echoes.
      if (absl::StrContains(line, "grep") || code.starts_with("/") ||
          absl::StrContains(line, "kernel_silent")) {
        ++searches;
        EXPECT_TRUE(absl::StrContains(line, pattern)) << file << ": " << line;
      }
    }
    EXPECT_GT(searches, 0) << file;
  }
}

TEST_F(KernelFailurePatternsTest, PressureProbeTestHoldsTheScriptsPattern) {
  // The guest test keeps its copy as adjacent string literals.
  std::string source = ReadRepoFile("test/qemu/pressure_probe_test.cc");
  std::string copy;
  std::string_view tail = source;
  constexpr std::string_view kDefinition = "kKernelFailRe =";
  tail.remove_prefix(tail.find(kDefinition) + kDefinition.size());
  tail = tail.substr(0, tail.find(';'));
  std::vector<std::string_view> pieces = absl::StrSplit(tail, '"');
  // The odd pieces are the ones between the quotes.
  for (size_t i = 1; i < pieces.size(); i += 2) copy.append(pieces[i]);
  EXPECT_EQ(copy, Between(script_, "KERNEL_FAIL_RE='", "'"));
}

}  // namespace
}  // namespace dcfs
