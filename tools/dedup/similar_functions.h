// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Functions that are nearly the same text, found by winnowing (Schleimer,
// Wilkerson and Aiken, "Winnowing: Local Algorithms for Document
// Fingerprinting", SIGMOD 2003): every run of kGram tokens is hashed, the least
// hash of each window of kWindow is a fingerprint, and two functions are as
// similar as the part of the smaller one's fingerprints that the other has, so
// that a function copied into a larger one is found too. Two functions that
// share a run of kGram + kWindow - 1 tokens share a fingerprint, whatever is
// around the run.
#ifndef DCFS_TOOLS_DEDUP_SIMILAR_FUNCTIONS_H_
#define DCFS_TOOLS_DEDUP_SIMILAR_FUNCTIONS_H_

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// chosen: shorter runs are idioms, longer ones miss copies that were changed
// (docs/plan/notes/duplicate-finder-2026-12-26.md).
inline constexpr size_t kGram = 10;
inline constexpr size_t kWindow = 5;

// The definition of a function.
struct FunctionTokens {
  std::string path;
  int first_line = 0;
  int last_line = 0;
  std::string name;
  // The tokens of its body, with ID, NUM, STR and CHR for each identifier,
  // number, string and character, so that a renamed copy is the same.
  std::vector<std::string> tokens;
};

// The functions as text, one a line, and back.
std::string FormatFunctions(std::span<const FunctionTokens> functions);
absl::StatusOr<std::vector<FunctionTokens>> ParseFunctions(
    std::string_view text);

struct SimilarityLimits {
  // A function with fewer tokens is not compared: a one-line helper is no copy
  // worth a line of the report.
  size_t fewest_tokens = 0;
  // The least part of the smaller one's fingerprints, in percent, that a pair
  // shares.
  size_t least_percent = 0;
};

struct SimilarPair {
  // Indexes of the functions compared, the first the lesser.
  size_t first = 0;
  size_t second = 0;
  // The fingerprints both have, and those the one with fewer has, a repeated
  // one each time.
  size_t shared = 0;
  size_t smaller = 0;
};

// The similar pairs of `functions`, the most copied text first: by the
// fingerprints shared, times the part of the smaller one's that they are.
std::vector<SimilarPair> SimilarPairs(std::span<const FunctionTokens> functions,
                                      const SimilarityLimits &limits);

// The families of the pairs as text: functions that pairs join, one with the
// next, are one family. The family of the first pair comes first.
std::string FormatFamilies(std::span<const FunctionTokens> functions,
                           std::span<const SimilarPair> pairs);

}  // namespace dcfs

#endif  // DCFS_TOOLS_DEDUP_SIMILAR_FUNCTIONS_H_
