// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/guest_table_checks.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/repo_shape/carried_copies.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

constexpr std::string_view kSlowLists = "test/qemu/guest/xfstests";
constexpr std::string_view kGuestLimits = "test/qemu/guest_limits.bzl";
constexpr std::string_view kUnmeasured =
    "test/qemu/guest_limits_unmeasured.txt";
constexpr Rule kTierRule("docs/rules/style/test-tiers.md");

constexpr std::array<std::string_view, 6> kBuilds = {
    "plain", "asan", "ubsan", "msan", "tsan", "coverage"};

// A timeout class of Bazel.
struct TimeoutClass {
  std::string_view name;
  int seconds = 0;
};
constexpr std::array<TimeoutClass, 4> kClasses = {{
    {.name = "short", .seconds = 60},
    {.name = "moderate", .seconds = 300},
    {.name = "long", .seconds = 900},
    {.name = "eternal", .seconds = 3600},
}};

// How long a guest may run in a test of `timeout` seconds, as bedrock's runner
// has it (@bedrock//test/qemu:sysrq_dump.h).
int GuestSeconds(int timeout) {
  constexpr int kMostReserved = 60;
  constexpr int kReservedShare = 4;
  return timeout - std::min(kMostReserved, timeout / kReservedShare);
}

// The number of tests in the list `path`.
int CountGenericTests(const SourceTree &tree, std::string_view path) {
  return static_cast<int>(absl::c_count_if(
      TextLines(tree.Text(path).value_or("")),
      [](std::string_view line) { return line.starts_with("generic/"); }));
}

// What the lines between `NAME = [` or `NAME = {` and its end hold.
std::string_view TableText(std::string_view bzl, std::string_view name) {
  std::string_view table;
  RE2::PartialMatch(
      bzl, absl::StrCat(R"((?ms)^)", name, R"( = [\[{]\n(.*?)^[\]}])"), &table);
  return table;
}

// A row of GUEST_LIMITS. The runs, the median and the date are for people.
struct GuestLimit {
  std::string label;
  std::string timeout_class;
  double longest = 0;  // seconds
  std::string build;   // which gave the longest run
};

std::optional<GuestLimit> ReadGuestLimit(std::string_view line) {
  static const absl::NoDestructor<RE2> kRow(
      R"re(    "(//[^"]+)": \("(\w+)", \d+, \d+(?:\.\d+)?, )re"
      R"re((\d+(?:\.\d+)?), "[^"]+", "(\w+)"\),)re");
  GuestLimit limit;
  if (!RE2::FullMatch(line, *kRow, &limit.label, &limit.timeout_class,
                      &limit.longest, &limit.build)) {
    return std::nullopt;
  }
  return limit;
}

std::vector<Refusal> GuestLimitProblems(
    const GuestLimit &limit, const absl::btree_set<std::string> &unmeasured) {
  std::vector<Refusal> refusals;
  if (!absl::c_contains(kBuilds, limit.build)) {
    refusals.emplace_back(
        Phrase::About(kGuestLimits, "has the build ", limit.build, " for ",
                      limit.label, ", which is none of ",
                      absl::StrJoin(kBuilds, ", ")),
        Phrase("name the build that gave the longest run"), kTierRule);
  }
  if (unmeasured.contains(limit.label)) {
    refusals.emplace_back(
        Phrase::About(kGuestLimits, "has ", limit.label,
                      " in GUEST_LIMITS and in UNMEASURED"),
        Phrase("delete it from UNMEASURED and from ", kUnmeasured), kTierRule);
  }
  const auto *timeout_class =
      absl::c_find_if(kClasses, [&limit](const TimeoutClass &candidate) {
        return candidate.name == limit.timeout_class;
      });
  if (timeout_class == kClasses.end()) {
    refusals.emplace_back(
        Phrase::About(kGuestLimits, "has the class ", limit.timeout_class,
                      " for ", limit.label,
                      ", which is none of short, moderate, long and eternal"),
        Phrase("set one of the four classes"), kTierRule);
    return refusals;
  }
  int seconds = GuestSeconds(timeout_class->seconds);
  if (2 * limit.longest > seconds) {
    refusals.emplace_back(
        Phrase::About(kGuestLimits, "has the class ", limit.timeout_class,
                      " for ", limit.label, ", which gives its guest ", seconds,
                      " s, under twice its longest run, ", limit.longest, " s"),
        Phrase("raise the class to the smallest that gives twice the longest "
               "run (short 45 s, moderate 240 s, long 840 s, eternal 3540 s), "
               "with the new observation"),
        kTierRule);
  }
  return refusals;
}

// The labels of UNMEASURED.
absl::btree_set<std::string> UnmeasuredLabels(std::string_view bzl) {
  static const absl::NoDestructor<RE2> kLabel(R"re((?m)^    "(//[^"]+)",$)re");
  absl::btree_set<std::string> labels;
  std::string_view table = TableText(bzl, "UNMEASURED");
  std::string label;
  while (RE2::FindAndConsume(&table, *kLabel, &label)) labels.insert(label);
  return labels;
}

// Where UNMEASURED and its list differ.
std::vector<Refusal> UnmeasuredProblems(
    const SourceTree &tree, const absl::btree_set<std::string> &unmeasured) {
  std::vector<Refusal> refusals;
  absl::btree_set<std::string> listed;
  for (const std::vector<std::string> &row : TableRows(tree, kUnmeasured)) {
    listed.insert(row.front());
  }
  for (const std::string &label : unmeasured) {
    if (listed.contains(label)) continue;
    refusals.emplace_back(
        Phrase::About(kGuestLimits, "has ", label,
                      " in UNMEASURED, and it is not in ", kUnmeasured),
        Phrase("measure the test and give it a row of GUEST_LIMITS, or add it "
               "to the list with a Grows: trailer"),
        kTierRule);
  }
  for (const std::string &label : listed) {
    if (unmeasured.contains(label)) continue;
    refusals.emplace_back(
        Phrase::About(kUnmeasured, "lists ", label,
                      ", which is not in UNMEASURED"),
        Phrase("delete the row, or put the label back in UNMEASURED"),
        kTierRule);
  }
  return refusals;
}

}  // namespace

std::vector<Refusal> XfstestsSlowShards(const SourceTree &tree) {
  static constexpr std::array<std::string_view, 3> kFilesystems = {
      "ext4", "xfs", "btrfs"};
  constexpr std::string_view kBuild = "test/qemu/BUILD.bazel";
  std::string_view table =
      TableText(tree.Text(kBuild).value_or(""), "XFSTESTS_SLOW_SHARDS");
  int common = CountGenericTests(tree, absl::StrCat(kSlowLists, ".slow"));
  std::vector<Refusal> refusals;
  for (std::string_view filesystem : kFilesystems) {
    int shards = 0;
    RE2::PartialMatch(table, absl::StrCat("\"", filesystem, R"(": (\d+),)"),
                      &shards);
    int tests =
        common + CountGenericTests(
                     tree, absl::StrCat(kSlowLists, ".", filesystem, ".slow"));
    // Two tests of 1,500 s fit the 3,400 s that a run has.
    int wanted = (tests + 1) / 2;
    if (shards == wanted) continue;
    refusals.emplace_back(
        Phrase::About(kBuild, "has ", shards, " slow shards for ", filesystem,
                      ", not ", wanted, " for its ", tests, " tests"),
        Phrase("set XFSTESTS_SLOW_SHARDS[\"", filesystem, "\"] to ", wanted,
               " and derive the order by cost in xfstests*.slow again"),
        Rule("docs/rules/style/load-agnostic-tests.md"));
  }
  return refusals;
}

std::vector<Refusal> GuestLimitTable(const SourceTree &tree) {
  std::string_view bzl = tree.Text(kGuestLimits).value_or("");
  absl::btree_set<std::string> unmeasured = UnmeasuredLabels(bzl);
  std::vector<Refusal> refusals = UnmeasuredProblems(tree, unmeasured);
  for (std::string_view line : TextLines(TableText(bzl, "GUEST_LIMITS"))) {
    std::string_view row = absl::StripAsciiWhitespace(line);
    if (row.empty() || row.starts_with('#')) continue;
    std::optional<GuestLimit> limit = ReadGuestLimit(line);
    if (limit.has_value()) {
      absl::c_move(GuestLimitProblems(*limit, unmeasured),
                   std::back_inserter(refusals));
      continue;
    }
    refusals.emplace_back(
        Phrase::About(kGuestLimits, "has a row that is not of the form: ", row),
        Phrase(
            R"(write `    "LABEL": ("CLASS", RUNS, MEDIAN, MAX, "DATE", )",
            R"("BUILD"),` on one line, with a comment on a line of its own)"),
        kTierRule);
  }
  return refusals;
}

}  // namespace dcfs
