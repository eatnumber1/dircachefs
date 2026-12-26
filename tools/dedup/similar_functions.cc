// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/dedup/similar_functions.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/fixed_array.h"
#include "absl/container/flat_hash_map.h"
#include "absl/crc/crc32c.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

constexpr size_t kPercent = 100;

// The fields of a function's line.
constexpr size_t kPath = 0;
constexpr size_t kFirst = 1;
constexpr size_t kLast = 2;
constexpr size_t kName = 3;
constexpr size_t kTokens = 4;
constexpr size_t kFields = 5;

// The fingerprints of a sequence of tokens, with how often each is taken: a
// repeated text has few, many times.
absl::btree_map<uint32_t, size_t> Fingerprints(
    std::span<const std::string> tokens) {
  std::vector<uint32_t> hashes;
  for (size_t i = 0; i + kGram <= tokens.size(); ++i) {
    // A crc, not absl::Hash: a report must not change from run to run.
    hashes.push_back(static_cast<uint32_t>(
        absl::ComputeCrc32c(absl::StrJoin(tokens.subspan(i, kGram), " "))));
  }
  absl::btree_map<uint32_t, size_t> fingerprints;
  if (hashes.empty()) return fingerprints;
  size_t window = std::min(kWindow, hashes.size());
  size_t taken = hashes.size();  // where the last one is: nowhere yet
  for (size_t begin = 0; begin + window <= hashes.size(); ++begin) {
    size_t least = begin;
    for (size_t i = begin; i < begin + window; ++i) {
      if (hashes[i] < hashes[least]) least = i;
    }
    if (least != taken) ++fingerprints[hashes[least]];
    taken = least;
  }
  return fingerprints;
}

}  // namespace

std::string FormatFunctions(std::span<const FunctionTokens> functions) {
  std::string text;
  for (const FunctionTokens &function : functions) {
    absl::StrAppend(&text, function.path, "\t", function.first_line, "\t",
                    function.last_line, "\t", function.name, "\t",
                    absl::StrJoin(function.tokens, " "), "\n");
  }
  return text;
}

absl::StatusOr<std::vector<FunctionTokens>> ParseFunctions(
    std::string_view text) {
  std::vector<FunctionTokens> functions;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields = absl::StrSplit(line, '\t');
    FunctionTokens function;
    if (fields.size() != kFields ||
        !absl::SimpleAtoi(fields[kFirst], &function.first_line) ||
        !absl::SimpleAtoi(fields[kLast], &function.last_line)) {
      return InvalidArgumentErrorBuilder() << "not a function: " << line;
    }
    function.path = fields[kPath];
    function.name = fields[kName];
    function.tokens = absl::StrSplit(fields[kTokens], ' ', absl::SkipEmpty());
    functions.push_back(std::move(function));
  }
  return functions;
}

std::vector<SimilarPair> SimilarPairs(std::span<const FunctionTokens> functions,
                                      const SimilarityLimits &limits) {
  absl::FixedArray<size_t> fingerprints(functions.size(), 0);
  // The functions that have each fingerprint, in ascending order, and how
  // often each has it.
  struct Holder {
    size_t function = 0;
    size_t times = 0;
  };
  absl::flat_hash_map<uint32_t, std::vector<Holder>> holders;
  for (size_t i = 0; i < functions.size(); ++i) {
    if (functions[i].tokens.size() < limits.fewest_tokens) continue;
    for (auto [fingerprint, times] : Fingerprints(functions[i].tokens)) {
      fingerprints[i] += times;
      holders[fingerprint].push_back({.function = i, .times = times});
    }
  }
  absl::flat_hash_map<std::pair<size_t, size_t>, size_t> shared;
  for (const auto &[fingerprint, of] : holders) {
    for (size_t i = 0; i < of.size(); ++i) {
      for (size_t j = i + 1; j < of.size(); ++j) {
        shared[{of[i].function, of[j].function}] +=
            std::min(of[i].times, of[j].times);
      }
    }
  }
  std::vector<SimilarPair> pairs;
  for (const auto &[pair, count] : shared) {
    size_t smaller =
        std::min(fingerprints[pair.first], fingerprints[pair.second]);
    if (count * kPercent < smaller * limits.least_percent) continue;
    pairs.push_back({.first = pair.first,
                     .second = pair.second,
                     .shared = count,
                     .smaller = smaller});
  }
  absl::c_sort(pairs, [](const SimilarPair &a, const SimilarPair &b) {
    size_t copied_a = a.shared * a.shared * b.smaller;
    size_t copied_b = b.shared * b.shared * a.smaller;
    return std::tie(copied_b, a.first, a.second) <
           std::tie(copied_a, b.first, b.second);
  });
  return pairs;
}

std::string FormatFamilies(std::span<const FunctionTokens> functions,
                           std::span<const SimilarPair> pairs) {
  // The number of each function's family: that of its least member.
  absl::FixedArray<size_t> family(functions.size());
  absl::c_iota(family, 0);
  for (const SimilarPair &pair : pairs) {
    auto [kept, joined] = std::minmax(family[pair.first], family[pair.second]);
    std::ranges::replace(family, joined, kept);
  }
  absl::flat_hash_map<size_t, std::vector<size_t>> members;
  for (size_t i = 0; i < functions.size(); ++i) members[family[i]].push_back(i);

  std::string families;
  size_t count = 0;
  for (const SimilarPair &pair : pairs) {
    auto of = members.find(family[pair.first]);
    if (of == members.end()) continue;  // an earlier pair wrote it
    ++count;
    absl::StrAppend(&families, "\n", of->second.size(),
                    " functions, two of them ",
                    pair.shared * kPercent / pair.smaller, "% the same\n");
    for (size_t index : of->second) {
      const FunctionTokens &function = functions[index];
      absl::StrAppend(&families, "  ", function.path, ":", function.first_line,
                      "-", function.last_line, " ", function.name, " (",
                      function.tokens.size(), " tokens)\n");
    }
    members.erase(of);
  }
  return absl::StrCat("Families of similar functions: ", count, ", of ",
                      pairs.size(), " pairs\n", families);
}

}  // namespace dcfs
