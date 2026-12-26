// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/xfstests_lists.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/types/span.h"
#include "bedrock/status.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

// What separates the reasons of a list entry that has one for each guest.
constexpr std::string_view kAlternative = " || ";
constexpr LazyRE2 kGuestPrefix = {.pattern_ = "^(qemu|uml): "};

// The words of each line of `text` that is neither blank nor a comment.
std::vector<std::vector<std::string_view>> Lines(std::string_view text) {
  std::vector<std::vector<std::string_view>> lines;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    std::vector<std::string_view> words =
        absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
    if (words.empty() || words.front().starts_with('#')) continue;
    lines.push_back(std::move(words));
  }
  return lines;
}

// The id of a line of the group list, whose tests may lack their directory.
std::string GroupListId(std::string_view name) {
  return absl::StrContains(name, '/') ? std::string(name)
                                      : absl::StrCat("generic/", name);
}

absl::btree_map<std::string_view, std::string_view> ById(
    std::span<const XfstestsEntry> entries) {
  absl::btree_map<std::string_view, std::string_view> by_id;
  for (const XfstestsEntry &entry : entries) {
    by_id.emplace(entry.id, entry.reason);
  }
  return by_id;
}

// Java's String.hashCode, in 32 bits: test/qemu/xfstests.bzl has it too.
uint32_t NameHash(std::string_view id) {
  constexpr uint32_t kMultiplier = 31;
  uint32_t hash = 0;
  for (char c : id) {
    hash = (hash * kMultiplier) + static_cast<unsigned char>(c);
  }
  return hash;
}

// Whether only some of the alternatives of `reason` say whose they are, which
// has no meaning.
bool IsMixed(std::string_view reason) {
  std::vector<std::string_view> parts = absl::StrSplit(reason, kAlternative);
  auto prefixed =
      static_cast<size_t>(absl::c_count_if(parts, [](std::string_view part) {
        return RE2::PartialMatch(part, *kGuestPrefix);
      }));
  return prefixed != 0 && prefixed != parts.size();
}

// The problems of one list, called `name`, by itself.
void AddEntryProblems(std::string_view name,
                      std::span<const XfstestsEntry> entries,
                      const absl::btree_set<std::string> &known,
                      std::vector<std::string> &problems) {
  absl::btree_set<std::string_view> seen;
  for (const auto &[id, reason] : entries) {
    if (reason.empty()) {
      problems.push_back(absl::StrCat("no reason: ", id, " (", name, ")"));
    }
    if (!seen.insert(id).second) {
      problems.push_back(absl::StrCat("listed twice: ", id, " (", name, ")"));
    }
    if (!known.contains(id)) {
      problems.push_back(
          absl::StrCat("not a test in the group list: ", id, " (", name, ")"));
    }
  }
}

// Adds a problem for each of `entries` that is not one of the tests that run.
void AddNotSelected(std::string_view name,
                    std::span<const XfstestsEntry> entries,
                    std::span<const std::string> selected,
                    std::span<const XfstestsEntry> excluded,
                    std::vector<std::string> &problems) {
  absl::btree_set<std::string_view> runs(selected.begin(), selected.end());
  auto left_out = ById(excluded);
  for (const auto &[id, reason] : entries) {
    if (left_out.contains(id)) {
      problems.push_back(absl::StrCat("both ", name, " and excluded: ", id));
    } else if (!runs.contains(id)) {
      problems.push_back(absl::StrCat(name, " but in no shard: ", id));
    }
  }
}

// What is wrong with the outcome `result` of a test that `failures` and
// `not_run` list or do not, or empty if nothing is.
std::string Difference(
    const XfstestsResult &result,
    const absl::btree_map<std::string_view, std::string_view> &failures,
    const absl::btree_map<std::string_view, std::string_view> &not_run,
    std::string_view guest) {
  const auto &[id, outcome, detail] = result;
  if (outcome == XfstestsOutcome::kNoResult) {
    return absl::StrCat("no result: ", id, "\n", detail);
  }
  bool may_fail = failures.contains(id);
  auto listed = not_run.find(id);
  if (outcome == XfstestsOutcome::kNotRun) {
    if (may_fail) {
      return absl::StrCat("listed as failing but did not run: ", id, " (",
                          detail, ")");
    }
    if (listed == not_run.end()) {
      return absl::StrCat("unexpected not run: ", id, " (", detail, ")");
    }
    if (XfstestsReasonIn(listed->second, guest) == detail) return "";
    return absl::StrCat("not-run reason changed: ", id, " (was \"",
                        listed->second, "\", now \"", detail, "\")");
  }
  // An entry for the other kind of guest alone says nothing of this one.
  if (listed != not_run.end() &&
      XfstestsReasonIn(listed->second, guest).has_value()) {
    return absl::StrCat("listed as not run but ran: ", id);
  }
  if (outcome == XfstestsOutcome::kPass) {
    return may_fail ? absl::StrCat("listed as failing but passed: ", id) : "";
  }
  return may_fail ? "" : absl::StrCat("unexpected failure: ", id, "\n", detail);
}

}  // namespace

std::vector<XfstestsEntry> XfstestsEntries(std::string_view text) {
  std::vector<XfstestsEntry> entries;
  for (const std::vector<std::string_view> &words : Lines(text)) {
    entries.push_back(
        {.id = std::string(words.front()),
         .reason = absl::StrJoin(absl::MakeConstSpan(words).subspan(1), " ")});
  }
  return entries;
}

std::vector<std::string> XfstestsInGroup(
    std::string_view group_list, std::string_view group,
    std::span<const XfstestsEntry> excluded) {
  auto left_out = ById(excluded);
  std::vector<std::string> ids;
  for (const std::vector<std::string_view> &words : Lines(group_list)) {
    std::string id = GroupListId(words.front());
    if (absl::c_linear_search(absl::MakeConstSpan(words).subspan(1), group) &&
        !left_out.contains(id)) {
      ids.push_back(id);
    }
  }
  absl::c_sort(ids);
  return ids;
}

absl::StatusOr<std::vector<std::string>> XfstestsShard(
    std::span<const std::string> ids, int shard, int shards) {
  if (shard < 1 || shard > shards) {
    return InvalidArgumentErrorBuilder()
           << "no shard " << shard << " of " << shards;
  }
  std::vector<std::string> kept;
  for (const std::string &id : ids) {
    if (!absl::c_all_of(id, absl::ascii_isprint)) {
      return InvalidArgumentErrorBuilder()
             << "not the name of a test: " << absl::CHexEscape(id);
    }
    if (NameHash(id) % static_cast<uint32_t>(shards) ==
        static_cast<uint32_t>(shard - 1)) {
      kept.push_back(id);
    }
  }
  return kept;
}

std::vector<std::string> XfstestsListProblems(
    std::string_view group_list, const XfstestsLists &lists,
    std::span<const std::string> selected) {
  absl::btree_set<std::string> known;
  for (const std::vector<std::string_view> &words : Lines(group_list)) {
    known.insert(GroupListId(words.front()));
  }
  std::vector<std::string> problems;
  AddEntryProblems("expected failures", lists.expected_failures, known,
                   problems);
  AddEntryProblems("not run", lists.not_run, known, problems);
  AddEntryProblems("excluded", lists.excluded, known, problems);
  AddNotSelected("expected to fail", lists.expected_failures, selected,
                 lists.excluded, problems);
  AddNotSelected("not run", lists.not_run, selected, lists.excluded, problems);
  auto failures = ById(lists.expected_failures);
  for (const auto &[id, reason] : lists.not_run) {
    if (failures.contains(id)) {
      problems.push_back(
          absl::StrCat("both expected to fail and not run: ", id));
    }
    if (IsMixed(reason)) {
      problems.push_back(
          absl::StrCat("a guest's reason beside one of no guest: ", id));
    }
  }
  return problems;
}

std::string XfstestsReason(std::string_view text) {
  // chosen: enough to tell the reasons apart, and one line in a list.
  constexpr size_t kLongest = 100;
  std::string reason(text.substr(0, text.find('\n')));
  RE2::GlobalReplace(&reason, "[0-9]+", "N");
  RE2::GlobalReplace(&reason, "[ \t]+", " ");
  return std::string(
      absl::StripAsciiWhitespace(std::string_view(reason).substr(0, kLongest)));
}

std::optional<std::string_view> XfstestsReasonIn(std::string_view listed,
                                                 std::string_view guest) {
  // A reason is one for each guest only if it starts with such a prefix.
  if (!RE2::PartialMatch(listed, *kGuestPrefix)) return listed;
  std::string prefix = absl::StrCat(guest, ": ");
  for (std::string_view part : absl::StrSplit(listed, kAlternative)) {
    if (absl::ConsumePrefix(&part, prefix)) return part;
  }
  return std::nullopt;
}

std::vector<std::string> XfstestsUnexpected(
    const XfstestsLists &lists, std::span<const std::string> ids,
    std::span<const XfstestsResult> results, std::string_view guest) {
  if (results.empty()) return {"no results"};
  std::vector<std::string> differences;
  absl::btree_map<std::string_view, const XfstestsResult &> by_id;
  for (const XfstestsResult &result : results) {
    if (by_id.emplace(result.id, result).second) continue;
    differences.push_back(absl::StrCat("two results: ", result.id));
  }
  auto failures = ById(lists.expected_failures);
  auto not_run = ById(lists.not_run);
  for (const std::string &id : ids) {
    auto result = by_id.find(id);
    std::string difference =
        result == by_id.end()
            ? absl::StrCat("no result: ", id)
            : Difference(result->second, failures, not_run, guest);
    if (!difference.empty()) differences.push_back(std::move(difference));
  }
  return differences;
}

}  // namespace dcfs
