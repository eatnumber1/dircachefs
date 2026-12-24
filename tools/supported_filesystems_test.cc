// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The file systems dcfs is supported on are one list (row F3064):
// SUPPORTED_FILESYSTEMS of test/qemu/filesystems.bzl, from which every macro
// of test/qemu takes its file systems. README.md's line "Supported file
// systems: ..." names exactly those, each has a test target that a landing or
// the nightly runs, and a target for a file system that is neither supported
// nor declared in UNSUPPORTED_FILESYSTEMS is refused: README names as
// supported exactly what the matrix runs.
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

// File systems a test target may be named for (<name>_<file system>) besides
// the supported ones: one of them needs UNSUPPORTED_FILESYSTEMS to say so.
constexpr std::string_view kOtherNames[] = {"nfs",   "f2fs",      "zfs",
                                            "tmpfs", "overlayfs", "fuse"};
// What a target's name may carry after its file system.
constexpr std::string_view kSuffixes[] = {"_uml", "_tcg", "_6_12", "_7_3",
                                          "_latest"};

std::vector<std::string> QuotedStrings(std::string_view list) {
  std::vector<std::string> names;
  for (size_t at = list.find('"'); at != std::string_view::npos;
       at = list.find('"', at)) {
    size_t end = list.find('"', at + 1);
    if (end == std::string_view::npos) break;
    names.emplace_back(list.substr(at + 1, end - at - 1));
    at = end + 1;
  }
  return names;
}

// The names in `NAME = [ ... ]` of a .bzl text.
std::vector<std::string> ListOf(std::string_view bzl, std::string_view name) {
  size_t at = bzl.find(absl::StrCat("\n", name, " = ["));
  if (at == std::string_view::npos) return {};
  size_t open = bzl.find('[', at);
  size_t close = bzl.find(']', open);
  return QuotedStrings(bzl.substr(open, close - open));
}

std::vector<std::string> ReadmeList(std::string_view readme) {
  constexpr std::string_view kLead = "Supported file systems: ";
  for (std::string_view line : absl::StrSplit(readme, '\n')) {
    if (!absl::ConsumePrefix(&line, kLead)) continue;
    absl::ConsumeSuffix(&line, ".");
    return absl::StrSplit(line, ", ", absl::SkipEmpty());
  }
  return {};
}

// The file system a target is named for, or "".
std::string FileSystemOf(std::string_view label,
                         const absl::btree_set<std::string> &known) {
  if (!absl::ConsumePrefix(&label, "//test/qemu:")) return "";
  for (std::string_view suffix : kSuffixes) absl::ConsumeSuffix(&label, suffix);
  for (const std::string &name : known) {
    if (absl::EndsWith(label, absl::StrCat("_", name))) return name;
  }
  return "";
}

std::vector<std::string> Problems(std::string_view readme, std::string_view bzl,
                                  const std::vector<std::string> &labels) {
  std::vector<std::string> problems;
  std::vector<std::string> supported = ListOf(bzl, "SUPPORTED_FILESYSTEMS");
  std::vector<std::string> unsupported = ListOf(bzl, "UNSUPPORTED_FILESYSTEMS");
  std::vector<std::string> shown = ReadmeList(readme);
  if (supported.empty()) {
    problems.emplace_back(
        "test/qemu/filesystems.bzl has no SUPPORTED_FILESYSTEMS list; fix: "
        "`SUPPORTED_FILESYSTEMS = [\"ext4\", ...]`");
  }
  if (shown != supported) {
    problems.push_back(absl::StrCat(
        "README.md says `Supported file systems: ", absl::StrJoin(shown, ", "),
        ".` and the nightly matrix runs ", absl::StrJoin(supported, ", "),
        "; fix: make the line say exactly what SUPPORTED_FILESYSTEMS says"));
  }
  absl::btree_set<std::string> known(supported.begin(), supported.end());
  known.insert(unsupported.begin(), unsupported.end());
  absl::btree_set<std::string> declared = known;
  for (std::string_view other : kOtherNames) known.insert(std::string(other));
  absl::btree_set<std::string> run;
  for (const std::string &label : labels) {
    std::string fs = FileSystemOf(label, known);
    if (fs.empty()) continue;
    run.insert(fs);
    if (!declared.contains(fs)) {
      problems.push_back(absl::StrCat(
          label, " is a test for ", fs,
          ", which is not in SUPPORTED_FILESYSTEMS or UNSUPPORTED_FILESYSTEMS "
          "of test/qemu/filesystems.bzl; fix: add ",
          fs,
          " to UNSUPPORTED_FILESYSTEMS, or to SUPPORTED_FILESYSTEMS when "
          "dcfs may start on it and README says so"));
    }
  }
  for (const std::string &fs : supported) {
    if (!run.contains(fs)) {
      problems.push_back(absl::StrCat(
          fs,
          " is supported and no target of a landing or the nightly is "
          "named for it; fix: a family on ",
          fs,
          ", or take it off the "
          "list"));
    }
  }
  return problems;
}

constexpr std::string_view kReadme = "x\nSupported file systems: ext4, xfs.\n";
constexpr std::string_view kBzl =
    "\nSUPPORTED_FILESYSTEMS = [\"ext4\", \"xfs\"]\n"
    "UNSUPPORTED_FILESYSTEMS = []\n";

TEST(SupportedFilesystemsTest, ReadmeAndTargetsThatNameExactlyTheListPass) {
  EXPECT_THAT(Problems(kReadme, kBzl,
                       {"//test/qemu:a_test_ext4", "//test/qemu:a_test_xfs_uml",
                        "//test/qemu:b_test"}),
              IsEmpty());
}

TEST(SupportedFilesystemsTest, AReadmeThatNamesAnotherListIsRefused) {
  EXPECT_THAT(Problems("Supported file systems: ext4, xfs, btrfs.\n", kBzl,
                       {"//test/qemu:a_test_ext4", "//test/qemu:a_test_xfs"}),
              ElementsAre(testing::HasSubstr("README.md says")));
  EXPECT_THAT(Problems("no line\n", kBzl,
                       {"//test/qemu:a_test_ext4", "//test/qemu:a_test_xfs"}),
              ElementsAre(testing::HasSubstr("README.md says")));
}

TEST(SupportedFilesystemsTest, ATargetForAnUndeclaredFilesystemIsRefused) {
  EXPECT_THAT(Problems(kReadme, kBzl,
                       {"//test/qemu:a_test_ext4", "//test/qemu:a_test_xfs",
                        "//test/qemu:a_test_nfs"}),
              ElementsAre(testing::HasSubstr("//test/qemu:a_test_nfs is a "
                                             "test for nfs")));
  // Declared as unsupported, it is no problem.
  EXPECT_THAT(Problems(kReadme,
                       "\nSUPPORTED_FILESYSTEMS = [\"ext4\", \"xfs\"]\n"
                       "UNSUPPORTED_FILESYSTEMS = [\"nfs\"]\n",
                       {"//test/qemu:a_test_ext4", "//test/qemu:a_test_xfs",
                        "//test/qemu:a_test_nfs"}),
              IsEmpty());
}

TEST(SupportedFilesystemsTest, ASupportedFilesystemWithNoTargetIsRefused) {
  EXPECT_THAT(
      Problems(kReadme, kBzl, {"//test/qemu:a_test_ext4"}),
      ElementsAre(testing::HasSubstr("xfs is supported and no target")));
}

std::string Slurp(std::string_view variable) {
  std::string path = dcfs::RequiredVariable(variable);
  absl::StatusOr<std::string> text = dcfs::ReadFileToString(path);
  EXPECT_TRUE(text.ok()) << variable << ": " << text.status();
  return text.value_or("");
}

// The tree: the targets a landing runs and those the daily suite holds.
TEST(SupportedFilesystemsTest, TheTreeNamesExactlyWhatItRuns) {
  std::vector<std::string> labels;
  for (std::string_view variable : {"LANDING_TESTS", "DAILY_TESTS"}) {
    for (std::string_view label :
         absl::StrSplit(Slurp(variable), '\n', absl::SkipEmpty())) {
      labels.emplace_back(label);
    }
  }
  EXPECT_THAT(Problems(Slurp("README"), Slurp("FILESYSTEMS_BZL"), labels),
              IsEmpty());
}

}  // namespace
