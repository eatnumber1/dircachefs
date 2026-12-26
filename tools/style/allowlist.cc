// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/allowlist.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "re2/re2.h"
#include "tools/style/function_listing.h"
#include "tools/style/rule_fixes.h"
#include "tools/style/tidy_output.h"

namespace dcfs {
namespace {

constexpr int kComplexityThreshold = 15;
constexpr std::string_view kComplexityRuleFile =
    "docs/rules/style/function-shape-mechanized.md";

// Whether the walks of `path` are judged: the matcher reports in every tree
// of ours, and only the product's order can escape.
bool CountsWalks(std::string_view path) {
  static const absl::NoDestructor<RE2> kProduct("^(bedrock|dcfs|fusewire)/");
  return RE2::PartialMatch(path, *kProduct);
}

// The keys of both maps.
template <typename Value>
absl::btree_set<FindingKey> KeysOf(
    const absl::btree_map<FindingKey, Value> &left,
    const absl::btree_map<FindingKey, Value> &right) {
  absl::btree_set<FindingKey> keys;
  for (const auto &[key, value] : left) {
    keys.insert(key);
  }
  for (const auto &[key, value] : right) {
    keys.insert(key);
  }
  return keys;
}

template <typename Value>
Value ValueOf(const absl::btree_map<FindingKey, Value> &values,
              const FindingKey &key) {
  auto found = values.find(key);
  return found == values.end() ? Value() : found->second;
}

void SortEachDown(absl::btree_map<FindingKey, std::vector<int>> &values) {
  for (auto &[key, of_key] : values) {
    absl::c_sort(of_key, std::greater<>());
  }
}

std::string NewComplexity(const FindingKey &key, int value,
                          std::string_view list) {
  return absl::StrCat("new: ", AllowlistLine(key, value),
                      " -- the function is over the threshold of ",
                      kComplexityThreshold,
                      " and has no row; fix: break it up, do not add it to ",
                      list, "; see ", kComplexityRuleFile);
}

std::string Raised(const FindingKey &key, int value, int row) {
  return absl::StrCat("raised: ", key.file, "|", key.function, "|", key.rule,
                      " has cognitive complexity ", value, ", the row says ",
                      row, "; fix: break the function up until it is at most ",
                      kComplexityThreshold, ", do not raise the row; see ",
                      kComplexityRuleFile);
}

// The problems of the functions named `key`: `have` are their complexities
// and `rows` the list's, paired largest to largest.
std::vector<std::string> ComplexityProblems(const FindingKey &key,
                                            std::span<const int> have,
                                            std::span<const int> rows,
                                            std::string_view list,
                                            bool may_be_stale) {
  std::vector<std::string> problems;
  size_t pairs = std::min(have.size(), rows.size());
  for (size_t at = 0; at < pairs; ++at) {
    if (have[at] > rows[at]) {
      problems.push_back(Raised(key, have[at], rows[at]));
    } else if (have[at] < rows[at] && may_be_stale) {
      problems.push_back(absl::StrCat("stale: ", AllowlistLine(key, rows[at]),
                                      " is now ", have[at], ": write `",
                                      AllowlistLine(key, have[at]), "` in ",
                                      list, " (the list only shrinks)"));
    }
  }
  for (int value : have.subspan(pairs)) {
    problems.push_back(NewComplexity(key, value, list));
  }
  if (may_be_stale) {
    for (int row : rows.subspan(pairs)) {
      problems.push_back(absl::StrCat(
          "stale: ", AllowlistLine(key, row),
          " has no function over the threshold now: delete the row in ", list,
          " (the list only shrinks)"));
    }
  }
  return problems;
}

std::string NewFinding(const FindingKey &key, int count, int known,
                       const AllowlistWords &words) {
  std::string start = absl::StrCat("new: ", AllowlistLine(key, count), " (",
                                   known, " known) -- ");
  if (!words.fix.empty()) {
    return absl::StrCat(start, words.fix, " ", words.path);
  }
  return absl::StrCat(start, "fix it; do not add it to ", words.path,
                      RuleFix(key.rule));
}

}  // namespace

absl::StatusOr<Allowlist> ParseAllowlist(std::string_view text) {
  // A function's name may hold `|` (operator|); a path and a check do not.
  static const absl::NoDestructor<RE2> kRow(R"(([^|]*)\|(.*)\|([^|]*)\|(\d+))");
  Allowlist list;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.starts_with('#')) {
      continue;
    }
    FindingKey key;
    int last = 0;
    if (!RE2::FullMatch(line, *kRow, &key.file, &key.function, &key.rule,
                        &last)) {
      return InvalidArgumentErrorBuilder()
             << "not a line `path|function|check|count`: " << line;
    }
    if (key.rule == kComplexityRule) {
      list.complexities[key].push_back(last);
    } else if (!list.counts.try_emplace(key, last).second) {
      return InvalidArgumentErrorBuilder() << "listed twice: " << line;
    }
  }
  SortEachDown(list.complexities);
  return list;
}

Allowlist TallyFindings(std::span<const StyleFinding> findings,
                        const FunctionListing &functions) {
  static const absl::NoDestructor<RE2> kComplexity(
      R"(cognitive complexity of (\d+))");
  Allowlist tally;
  for (const StyleFinding &finding : findings) {
    FindingKey key{
        .file = finding.file,
        .function = EnclosingFunction(functions, finding.file, finding.line),
        .rule = finding.rule};
    if (finding.rule == kComplexityRule) {
      // A message with no number leaves 0, which has no row: it is refused.
      int value = 0;
      RE2::PartialMatch(finding.message, *kComplexity, &value);
      tally.complexities[key].push_back(value);
      continue;
    }
    if (finding.rule == kUnorderedRule) {
      if (!CountsWalks(finding.file)) {
        continue;
      }
      absl::StrAppend(&key.function, "(", finding.message, ")");
    }
    ++tally.counts[key];
  }
  SortEachDown(tally.complexities);
  return tally;
}

Allowlist Filtered(const Allowlist &list,
                   absl::FunctionRef<bool(const FindingKey &)> keep) {
  Allowlist kept;
  for (const auto &[key, count] : list.counts) {
    if (keep(key)) {
      kept.counts.try_emplace(key, count);
    }
  }
  for (const auto &[key, values] : list.complexities) {
    if (keep(key)) {
      kept.complexities.try_emplace(key, values);
    }
  }
  return kept;
}

std::vector<std::string> AllowlistProblems(const Allowlist &found,
                                           const Allowlist &allowed,
                                           const AllowlistWords &words,
                                           StaleLines stale) {
  auto may_be_stale = [stale](const FindingKey &key) {
    return stale == StaleLines::kAll || key.file.ends_with(".cc");
  };
  std::vector<std::string> problems;
  for (const FindingKey &key : KeysOf(found.counts, allowed.counts)) {
    int count = ValueOf(found.counts, key);
    int known = ValueOf(allowed.counts, key);
    if (count > known) {
      problems.push_back(NewFinding(key, count, known, words));
    } else if (count < known && may_be_stale(key)) {
      problems.push_back(absl::StrCat("stale: ", AllowlistLine(key, known),
                                      " now has ", count,
                                      ": lower or delete the line in ",
                                      words.path, " (the list only shrinks)"));
    }
  }
  for (const FindingKey &key :
       KeysOf(found.complexities, allowed.complexities)) {
    absl::c_move(ComplexityProblems(key, ValueOf(found.complexities, key),
                                    ValueOf(allowed.complexities, key),
                                    words.path, may_be_stale(key)),
                 std::back_inserter(problems));
  }
  return problems;
}

std::string AllowlistLine(const FindingKey &key, int last) {
  return absl::StrCat(key.file, "|", key.function, "|", key.rule, "|", last);
}

}  // namespace dcfs
