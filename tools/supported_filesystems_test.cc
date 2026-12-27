// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The file systems dcfs is supported on are one list (row F3064):
// SUPPORTED_FILESYSTEMS of test/qemu/filesystems.bzl, from which every macro
// of test/qemu takes its file systems. README.md's line "Supported file
// systems: ..." names exactly those, each has a test target that a submission
// or the nightly runs, and a target for a file system that is neither supported
// nor declared in UNSUPPORTED_FILESYSTEMS is refused: README names as
// supported exactly what the matrix runs.
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_runners.h"
#include "tools/guest_test_graph.h"
#include "tools/test_environment.h"

namespace {

using ::dcfs::GuestRule;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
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
          " is supported and no target of a submission or the nightly is "
          "named for it; fix: a family on ",
          fs,
          ", or take it off the "
          "list"));
    }
  }
  return problems;
}

// What a name may carry after its file system, as refusals.bzl's
// fs_family_of leaves it off.
constexpr std::string_view kFamilySuffixes[] = {"_uml", "_tcg",    "_6_12",
                                                "_7_3", "_latest", "_journal"};

// The family and the file system of a target's name (fs_family_of of
// test/qemu/refusals.bzl), or nothing for a name that carries none or two.
std::optional<std::pair<std::string, std::string>> FamilyOf(
    std::string_view label, const std::vector<std::string> &filesystems) {
  if (!absl::ConsumePrefix(&label, "//test/qemu:")) return std::nullopt;
  std::string name(label);
  std::string padded = absl::StrCat(name, "_");
  std::string found_fs;
  size_t at = 0;
  int found = 0;
  for (const std::string &fs : filesystems) {
    size_t where = padded.find(absl::StrCat("_", fs, "_"));
    if (where == std::string::npos) continue;
    ++found;
    found_fs = fs;
    at = where;
  }
  if (found != 1) return std::nullopt;
  std::string_view after =
      std::string_view(name).substr(at + found_fs.size() + 1);
  absl::ConsumePrefix(&after, "_journal");
  std::string family = absl::StrCat(name.substr(0, at), after);
  std::string_view rest = family;
  for (size_t round = 0; round < std::size(kFamilySuffixes); ++round) {
    for (std::string_view suffix : kFamilySuffixes) {
      absl::ConsumeSuffix(&rest, suffix);
    }
  }
  return std::make_pair(std::string(rest), found_fs);
}

// A moved general family (GENERAL_FAMILIES less NOT_YET_MOVED) is run before
// a submission on ext4 without a journal and at night on all the others: its
// <name>_ext4 has no journal and is no manual test, every other target of it
// is manual and in the daily suite, and its <name>_ext4_journal exists. A
// family whose night is missing a target would go unrun.
std::optional<std::string> TargetProblem(const std::string &label,
                                         const GuestRule &rule,
                                         const std::string &family,
                                         std::string_view ci,
                                         const dcfs::Suites &suites) {
  bool manual = absl::c_linear_search(rule.tags, "manual");
  bool no_journal = absl::c_any_of(rule.args, [](const std::string &arg) {
    return absl::StrContains(arg, "^has_journal");
  });
  // A target a presubmit runs is on ext4 without a journal: the family's
  // <name>_ext4, or another of its own (a smoke test under TCG).
  bool is_ext4_submission =
      label == absl::StrCat("//test/qemu:", family, "_ext4");
  if (!manual && no_journal && absl::StrContains(label, "_ext4")) {
    return std::nullopt;
  }
  if (is_ext4_submission) {
    return absl::StrCat(
        label, " is the presubmit's ext4 of a moved family and ",
        manual ? "is manual" : "has a journal",
        "; fix: it is run before a submission on ext4 without a journal "
        "(NO_JOURNAL_MKFS on its backing disk)");
  }
  if (manual &&
      !dcfs::RunnerOf(label, rule, ci, suites, /*nightly=*/true).empty()) {
    return std::nullopt;
  }
  return absl::StrCat(
      label, " is a target of a moved family that no presubmit runs and ",
      manual ? "no night runs (a scheduled job's suite or tag)"
             : "is not manual",
      "; fix: tag it manual so that daily_manual_tests holds it, or give it "
      "the tag a scheduled job selects");
}

// The targets a test_suite expands to, those of the suites it holds too.
absl::btree_set<std::string> ExpandedBy(
    const absl::btree_map<std::string, GuestRule> &suites,
    const std::string &suite) {
  absl::btree_set<std::string> expanded;
  std::vector<std::string> work = {suite};
  absl::btree_set<std::string> seen;
  while (!work.empty()) {
    std::string at = std::move(work.back());
    work.pop_back();
    if (!seen.insert(at).second) continue;
    auto found = suites.find(at);
    if (found == suites.end()) continue;
    for (const std::string &member : found->second.inputs) {
      expanded.insert(member);
      work.push_back(member);
    }
  }
  return expanded;
}

// `bazel test //...` expands a test_suite that is not manual to the tests it
// holds, whatever their own tags: a manual night target of a moved family
// that such a suite holds is run before every submission, on every file system
// (F3064). `suites` are the test_suites of the tree, by label.
std::vector<std::string> SuiteProblems(
    const absl::btree_map<std::string, GuestRule> &rules,
    const absl::btree_map<std::string, GuestRule> &suites,
    const absl::btree_set<std::string> &moved,
    const std::vector<std::string> &filesystems) {
  std::vector<std::string> problems;
  for (const auto &[suite, rule] : suites) {
    if (absl::c_linear_search(rule.tags, "manual")) continue;
    for (const std::string &member : ExpandedBy(suites, suite)) {
      auto target = rules.find(member);
      auto family = FamilyOf(member, filesystems);
      if (target == rules.end() || !family.has_value() ||
          !moved.contains(family->first) ||
          !absl::c_linear_search(target->second.tags, "manual")) {
        continue;
      }
      problems.push_back(absl::StrCat(
          suite, " is not manual, so a presubmit expands it and runs ", member,
          ", a night target of a moved family; fix: tag the suite manual (it "
          "stays runnable by name), or take the target out of it"));
    }
  }
  return problems;
}

std::vector<std::string> MovedProblems(
    const absl::btree_map<std::string, GuestRule> &rules, std::string_view ci,
    const dcfs::Suites &suites, const absl::btree_set<std::string> &moved,
    const std::vector<std::string> &filesystems,
    const absl::btree_set<std::string> &exceptions = {},
    const absl::btree_map<std::string, GuestRule> &tree_suites = {}) {
  std::vector<std::string> problems;
  absl::btree_set<std::string> has_journal_target;
  for (const auto &[label, rule] : rules) {
    auto parsed = FamilyOf(label, filesystems);
    if (!parsed.has_value() || !moved.contains(parsed->first)) continue;
    // <name>_ext4_journal, its runner's (<name>_ext4_journal_uml), or the
    // file system before the name's end (setid_diff_test_ext4_journal_op).
    if (absl::StrContains(label, "_ext4_journal")) {
      has_journal_target.insert(parsed->first);
    }
    // A presubmit runs it all the same (PRESUBMIT_EXCEPTIONS): <family>:<fs>.
    if (exceptions.contains(absl::StrCat(parsed->first, ":", parsed->second)) &&
        !absl::c_linear_search(rule.tags, "manual")) {
      continue;
    }
    if (std::optional<std::string> problem =
            TargetProblem(label, rule, parsed->first, ci, suites)) {
      problems.push_back(*std::move(problem));
    }
  }
  for (std::string &problem :
       SuiteProblems(rules, tree_suites, moved, filesystems)) {
    problems.push_back(std::move(problem));
  }
  for (const std::string &family : moved) {
    if (!has_journal_target.contains(family)) {
      problems.push_back(absl::StrCat(
          family, " has moved and has no ", family,
          "_ext4_journal, so no night runs it on ext4 with a journal"));
    }
  }
  return problems;
}

GuestRule Target(std::vector<std::string> tags,
                 std::vector<std::string> args = {}) {
  GuestRule rule;
  rule.tags = std::move(tags);
  rule.args = std::move(args);
  return rule;
}

// The workflow of the cases: a nightly job that runs a suite, and one that
// runs the tests of a kernel by their tag.
constexpr std::string_view kCi =
    "on:\n"
    "  schedule:\n"
    "    - cron: \"11 8 * * *\"\n"
    "    - cron: \"17 5 * * 1\"\n"
    "jobs:\n"
    "  nightly:\n"
    "    if: ${{ github.event.schedule == '11 8 * * *' }}\n"
    "    steps:\n"
    "      - run: go -- //test/qemu:daily\n"
    "  kernels:\n"
    "    if: ${{ github.event.schedule == '11 8 * * *' }}\n"
    "    steps:\n"
    "      - run: go --tag=dcfs-kernel-6-12 --include-manual\n"
    "  weekly:\n"
    "    if: ${{ github.event.schedule == '17 5 * * 1' }}\n"
    "    steps:\n"
    "      - run: go -- //test/qemu:weekly\n"
    "  push:\n"
    "    steps:\n"
    "      - run: go --tag=xfstests\n"
    "  notweekly:\n"
    "    if: ${{ github.event.schedule != '17 5 * * 1' }}\n"
    "    steps:\n"
    "      - run: go -- //test/qemu:notweekly\n"
    "  notnightly:\n"
    "    if: ${{ github.event.schedule != '11 8 * * *' }}\n"
    "    steps:\n"
    "      - run: go -- //test/qemu:notnightly\n"
    "  quoted:\n"
    "    if: ${{ github.event.schedule == \"11 8 * * *\" }}\n"
    "    steps:\n"
    "      - run: go -- //test/qemu:quoted\n"
    "  person:\n"
    "    if: ${{ github.event_name == 'workflow_dispatch' }}\n"
    "    steps:\n"
    "      - run: go --tag=by-hand --include-manual\n";

dcfs::Suites DailySuite(absl::btree_set<std::string> tests) {
  return {{"//test/qemu:daily", std::move(tests)}};
}

// What the guard must not let through (Main's read): a manual target whose
// tag a push job selects without --include-manual is left out of that
// listing; a tag only a person's job selects is run by nobody; a suite only
// the weekly job runs is no night's.
TEST(MovedFamiliesTest,
     ATagWithoutIncludeManualAPersonsJobAndAWeeklyAreRefused) {
  std::vector<std::string> fss = {"ext4", "xfs", "btrfs"};
  auto family = [](std::vector<std::string> xfs_tags) {
    return absl::btree_map<std::string, GuestRule>{
        {"//test/qemu:a_test_ext4",
         Target({}, {"'vdb:ext4:64M:-O ^has_journal'"})},
        {"//test/qemu:a_test_ext4_journal", Target({"manual", "xfstests"})},
        {"//test/qemu:a_test_xfs", Target(std::move(xfs_tags))}};
  };
  dcfs::Suites daily = DailySuite({"//test/qemu:a_test_ext4_journal"});
  // The push job's --tag=xfstests selects no manual test: only a suite or a
  // tag with --include-manual makes a manual target run.
  EXPECT_THAT(
      MovedProblems(family({"manual", "xfstests"}), kCi, daily, {"a_test"},
                    fss),
      ElementsAre(HasSubstr("a_test_xfs is a target of a moved family "
                            "that no presubmit runs and no night runs")));
  EXPECT_THAT(
      MovedProblems(family({"manual", "by-hand"}), kCi, daily, {"a_test"}, fss),
      ElementsAre(HasSubstr("a_test_xfs is a target of a moved family")));
  // Only the weekly job's suite holds a_test_xfs.
  dcfs::Suites weekly = daily;
  weekly["//test/qemu:weekly"] = {"//test/qemu:a_test_xfs"};
  EXPECT_THAT(
      MovedProblems(family({"manual"}), kCi, weekly, {"a_test"}, fss),
      ElementsAre(HasSubstr("a_test_xfs is a target of a moved family")));
  // The kernel variant's tag with --include-manual, in a nightly job, passes.
  EXPECT_THAT(MovedProblems(family({"manual", "dcfs-kernel-6-12"}), kCi, daily,
                            {"a_test"}, fss),
              IsEmpty());
  // A job that runs on every schedule but the weekly one, or whose condition
  // quotes the nightly cron with double quotes, is a night's; one that runs
  // on every schedule but the nightly one is not.
  for (std::string_view name : {"notweekly", "quoted"}) {
    SCOPED_TRACE(name);
    dcfs::Suites held = daily;
    held[absl::StrCat("//test/qemu:", name)] = {"//test/qemu:a_test_xfs"};
    EXPECT_THAT(MovedProblems(family({"manual"}), kCi, held, {"a_test"}, fss),
                IsEmpty());
  }
  dcfs::Suites not_nightly = daily;
  not_nightly["//test/qemu:notnightly"] = {"//test/qemu:a_test_xfs"};
  EXPECT_THAT(
      MovedProblems(family({"manual"}), kCi, not_nightly, {"a_test"}, fss),
      ElementsAre(HasSubstr("a_test_xfs is a target of a moved family")));
  // A cron string that is not read counts as not nightly.
  std::string odd(kCi);
  constexpr std::string_view kDaily = "11 8 * * *";
  for (size_t at = odd.find(kDaily); at != std::string::npos;
       at = odd.find(kDaily, at)) {
    odd.replace(at, kDaily.size(), "11 8 */2 * *");
  }
  // A cron string of four fields is no daily one either.
  std::string four(kCi);
  for (size_t at = four.find(kDaily); at != std::string::npos;
       at = four.find(kDaily, at)) {
    four.replace(at, kDaily.size(), "11 8 * *");
  }
  EXPECT_THAT(MovedProblems(family({"manual", "dcfs-kernel-6-12"}), four, daily,
                            {"a_test"}, fss),
              ElementsAre(HasSubstr("a_test_ext4_journal is a target"),
                          HasSubstr("a_test_xfs is a target")));
  EXPECT_THAT(MovedProblems(family({"manual", "dcfs-kernel-6-12"}), odd, daily,
                            {"a_test"}, fss),
              ElementsAre(HasSubstr("a_test_ext4_journal is a target"),
                          HasSubstr("a_test_xfs is a target")));
}

TEST(MovedFamiliesTest, AMovedFamilyIsRunBeforeASubmissionAndEveryNight) {
  std::vector<std::string> fss = {"ext4", "xfs", "btrfs"};
  absl::btree_map<std::string, GuestRule> rules = {
      {"//test/qemu:a_test_ext4",
       Target({}, {"'vdb:ext4:64M:-O ^has_journal'"})},
      {"//test/qemu:a_test_ext4_journal", Target({"manual"})},
      {"//test/qemu:a_test_xfs", Target({"manual"})},
      {"//test/qemu:a_test_btrfs", Target({"manual"})},
      // A kernel variant is no member of the daily suite: its tag is run.
      {"//test/qemu:a_test_xfs_6_12", Target({"manual", "dcfs-kernel-6-12"})},
      {"//test/qemu:b_test_xfs", Target({})}};
  dcfs::Suites daily =
      DailySuite({"//test/qemu:a_test_ext4_journal", "//test/qemu:a_test_xfs",
                  "//test/qemu:a_test_btrfs"});
  EXPECT_THAT(MovedProblems(rules, kCi, daily, {"a_test"}, fss), IsEmpty());
  // Another target of its own that a presubmit runs, on ext4 without a journal
  // (a smoke test under TCG), is no problem; the same with a journal is.
  absl::btree_map<std::string, GuestRule> with_tcg = rules;
  with_tcg["//test/qemu:a_test_ext4_tcg"] =
      Target({}, {"'vdb:ext4:64M:-O ^has_journal'"});
  EXPECT_THAT(MovedProblems(with_tcg, kCi, daily, {"a_test"}, fss), IsEmpty());
  with_tcg["//test/qemu:a_test_ext4_tcg"] = Target({}, {"'vdb:ext4:64M'"});
  EXPECT_THAT(MovedProblems(with_tcg, kCi, daily, {"a_test"}, fss),
              ElementsAre(HasSubstr("a_test_ext4_tcg is a target of a moved "
                                    "family that no presubmit runs and is not "
                                    "manual")));
  // A presubmit runs a_test on btrfs all the same, when PRESUBMIT_EXCEPTIONS
  // says so; otherwise it is a target no submission should run.
  absl::btree_map<std::string, GuestRule> with_btrfs = rules;
  with_btrfs["//test/qemu:a_test_btrfs"] = Target({});
  EXPECT_THAT(
      MovedProblems(with_btrfs, kCi, daily, {"a_test"}, fss, {"a_test:btrfs"}),
      IsEmpty());
  EXPECT_THAT(MovedProblems(with_btrfs, kCi, daily, {"a_test"}, fss),
              ElementsAre(HasSubstr("a_test_btrfs is a target of a moved "
                                    "family that no presubmit runs and is not "
                                    "manual")));
  // b_test has not moved: nothing is asked of it.
  EXPECT_THAT(MovedProblems(rules, kCi, daily, {}, fss), IsEmpty());
  // A target no suite holds, one whose kernel tag no job selects, one that is
  // not manual, a submission ext4 with a journal, a manual submission, and a
  // family with no ext4 with a journal.
  EXPECT_THAT(MovedProblems(rules, kCi,
                            DailySuite({"//test/qemu:a_test_ext4_journal",
                                        "//test/qemu:a_test_xfs"}),
                            {"a_test"}, fss),
              ElementsAre(HasSubstr("a_test_btrfs is a target of a moved "
                                    "family that no presubmit runs and no "
                                    "night runs")));
  absl::btree_map<std::string, GuestRule> bad = rules;
  bad["//test/qemu:a_test_xfs_6_12"] = Target({"manual", "dcfs-kernel-7-3"});
  EXPECT_THAT(MovedProblems(bad, kCi, daily, {"a_test"}, fss),
              ElementsAre(HasSubstr("a_test_xfs_6_12 is a target of a moved "
                                    "family that no presubmit runs and no "
                                    "night runs")));
  bad = rules;
  bad["//test/qemu:a_test_xfs"] = Target({});
  bad["//test/qemu:a_test_ext4"] = Target({}, {"'vdb:ext4:64M'"});
  EXPECT_THAT(
      MovedProblems(bad, kCi, daily, {"a_test"}, fss),
      ElementsAre(HasSubstr("a_test_ext4 is the presubmit's ext4 of a "
                            "moved family and has a journal"),
                  HasSubstr("a_test_xfs is a target of a moved family "
                            "that no presubmit runs and is not manual")));
  bad = rules;
  bad["//test/qemu:a_test_ext4"] =
      Target({"manual"}, {"'vdb:ext4:64M:-O ^has_journal'"});
  EXPECT_THAT(MovedProblems(bad, kCi, daily, {"a_test"}, fss),
              ElementsAre(HasSubstr("is manual")));
  bad = rules;
  bad.erase("//test/qemu:a_test_ext4_journal");
  EXPECT_THAT(MovedProblems(bad, kCi, daily, {"a_test"}, fss),
              ElementsAre(HasSubstr("a_test has moved and has no "
                                    "a_test_ext4_journal")));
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

// The tree: the targets a presubmit runs and those the daily suite holds.
TEST(SupportedFilesystemsTest, TheTreeNamesExactlyWhatItRuns) {
  std::vector<std::string> labels;
  for (std::string_view variable : {"PRESUBMIT_TESTS", "DAILY_TESTS"}) {
    for (std::string_view label :
         absl::StrSplit(Slurp(variable), '\n', absl::SkipEmpty())) {
      labels.emplace_back(label);
    }
  }
  EXPECT_THAT(Problems(Slurp("README"), Slurp("FILESYSTEMS_BZL"), labels),
              IsEmpty());
}

GuestRule Suite(std::vector<std::string> tests,
                std::vector<std::string> tags = {}) {
  GuestRule rule;
  rule.kind = "test_suite";
  rule.inputs = std::move(tests);
  rule.tags = std::move(tags);
  return rule;
}

// `bazel test //...` expands a suite that is not manual to the manual tests it
// holds, and a presubmit runs them: the guard read the tags of the rules and
// not what the presubmit expands to.
TEST(MovedFamiliesTest, ASuiteWithoutManualThatHoldsANightTargetIsRefused) {
  std::vector<std::string> fss = {"ext4", "xfs", "btrfs"};
  absl::btree_map<std::string, GuestRule> rules = {
      {"//test/qemu:a_test_ext4",
       Target({}, {"'vdb:ext4:64M:-O ^has_journal'"})},
      {"//test/qemu:a_test_ext4_journal", Target({"manual"})},
      {"//test/qemu:a_test_xfs", Target({"manual"})},
      {"//test/qemu:b_test_xfs", Target({})},
      {"//test/qemu:c_test_xfs", Target({"manual"})}};
  dcfs::Suites daily =
      DailySuite({"//test/qemu:a_test_ext4_journal", "//test/qemu:a_test_xfs"});
  absl::btree_set<std::string> moved = {"a_test"};
  // No suite named: nothing to say (the suites of the tree are not read).
  EXPECT_THAT(MovedProblems(rules, kCi, daily, moved, fss), IsEmpty());
  absl::btree_map<std::string, GuestRule> suites = {
      {"//test/qemu:a_test_xfs_suite",
       Suite({"//test/qemu:a_test_xfs", "//test/qemu:b_test_xfs"})}};
  EXPECT_THAT(
      MovedProblems(rules, kCi, daily, moved, fss, {}, suites),
      ElementsAre(AllOf(
          HasSubstr(
              "//test/qemu:a_test_xfs_suite is not manual, so a presubmit "
              "expands it and runs //test/qemu:a_test_xfs, a night "
              "target of a moved family"),
          HasSubstr("fix: tag the suite manual"))));
  // A manual suite, the presubmit's ext4 target, a target of another family
  // (c_test has not moved) and a non-manual target are no problem.
  suites = {
      {"//test/qemu:manual_suite",
       Suite({"//test/qemu:a_test_xfs"}, {"manual"})},
      {"//test/qemu:submission_suite", Suite({"//test/qemu:a_test_ext4"})},
      {"//test/qemu:other_suite", Suite({"//test/qemu:c_test_xfs"})},
      {"//test/qemu:plain_suite", Suite({"//test/qemu:b_test_xfs"})}};
  EXPECT_THAT(MovedProblems(rules, kCi, daily, moved, fss, {}, suites),
              IsEmpty());
  // A suite that holds a suite expands it, whatever the inner one's tags.
  suites = {
      {"//test/qemu:outer", Suite({"//test/qemu:inner"})},
      {"//test/qemu:inner", Suite({"//test/qemu:a_test_xfs"}, {"manual"})}};
  EXPECT_THAT(
      MovedProblems(rules, kCi, daily, moved, fss, {}, suites),
      ElementsAre(HasSubstr("//test/qemu:outer is not manual, so a presubmit "
                            "expands it and runs //test/qemu:a_test_xfs")));
}

TEST(MovedFamiliesTest,
     EveryMovedFamilyOfTheTreeIsRunBeforeASubmissionAndEveryNight) {
  std::string bzl = Slurp("FILESYSTEMS_BZL");
  std::vector<std::string> general = ListOf(bzl, "GENERAL_FAMILIES");
  std::vector<std::string> not_yet = ListOf(bzl, "NOT_YET_MOVED");
  absl::btree_set<std::string> moved;
  for (const std::string &family : general) {
    if (!absl::c_linear_search(not_yet, family)) moved.insert(family);
  }
  dcfs::Suites suites;
  for (std::string_view word : absl::StrSplit(
           dcfs::RequiredVariable("SUITE_TESTS"), ' ', absl::SkipEmpty())) {
    std::pair<std::string_view, std::string_view> pair =
        absl::StrSplit(word, '=');
    absl::StatusOr<std::string> text =
        dcfs::ReadFileToString(std::string(pair.second));
    EXPECT_TRUE(text.ok()) << pair.second << ": " << text.status();
    for (std::string_view test :
         absl::StrSplit(text.value_or(""), '\n', absl::SkipEmpty())) {
      suites[std::string(pair.first)].insert(std::string(test));
    }
  }
  absl::btree_map<std::string, GuestRule> rules =
      dcfs::ReadGuestGraph(Slurp("TEST_GRAPH"));
  std::vector<std::string> exceptions = ListOf(bzl, "PRESUBMIT_EXCEPTIONS");
  EXPECT_THAT(MovedProblems(rules, Slurp("CI_YML"), suites, moved,
                            ListOf(bzl, "SUPPORTED_FILESYSTEMS"),
                            absl::btree_set<std::string>(exceptions.begin(),
                                                         exceptions.end()),
                            dcfs::ReadGuestGraph(Slurp("QEMU_SUITES"))),
              IsEmpty());
}

}  // namespace
