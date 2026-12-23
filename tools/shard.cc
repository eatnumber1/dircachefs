// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Deals the suite's test targets out to CI
// shards. Reads `SIZE LABEL` lines on standard input (any order, duplicates
// allowed) and prints the labels of shard I of N, one per line: the unique
// lines sorted by size (small, medium, large, enormous), then label, dealt out
// by index modulo N, so each size is spread over the shards.
// Usage: shard I N < size-label-lines     (0 <= I < N)
// Exit status: 2 for bad arguments, 1 if a line has an unknown size (the
// other lines are still dealt out), else 0.
#include <cstddef>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"

namespace {

constexpr int kUsageStatus = 2;
constexpr int kUnknownSizeStatus = 1;

// The rank of a size name, or 0 for one that is not.
int SizeRank(std::string_view size) {
  static const absl::NoDestructor<absl::btree_map<std::string_view, int>>
      kRanks({{"small", 1}, {"medium", 2}, {"large", 3}, {"enormous", 4}});
  auto found = kRanks->find(size);
  return found == kRanks->end() ? 0 : found->second;
}

// The shard index and count from the arguments, if they are `I N` with
// 0 <= I < N and N >= 1, both decimal digits only and with no leading zero
// (the script it replaced refused them too: bash read 010 as octal).
bool ParseArguments(const std::vector<std::string_view> &args, size_t *index,
                    size_t *count) {
  constexpr size_t kArguments = 2;
  if (args.size() != kArguments) return false;
  for (std::string_view text : args) {
    if (text.empty() || (text.size() > 1 && text[0] == '0') ||
        text.find_first_not_of("0123456789") != std::string_view::npos) {
      return false;
    }
  }
  return absl::SimpleAtoi(args[0], index) && absl::SimpleAtoi(args[1], count) &&
         *count >= 1 && *index < *count;
}

// The unique (rank, label) pairs of standard input, in byte order, and
// whether a line had an unknown size.
bool ReadTargets(absl::btree_set<std::pair<int, std::string>> *targets) {
  bool all_known = true;
  std::string line;
  while (std::getline(std::cin, line)) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
    std::string_view size = fields.empty() ? "" : fields[0];
    std::string_view label = fields.size() < 2 ? "" : fields[1];
    int rank = SizeRank(size);
    if (rank == 0) {
      std::cerr << "shard: unknown size \"" << size << "\" for " << label
                << "\n";
      all_known = false;
      continue;
    }
    targets->emplace(rank, std::string(label));
  }
  return all_known;
}

}  // namespace

int main(int argc, char **argv) {
  size_t index = 0;
  size_t count = 0;
  // The one place argv gets a length: the rest of main indexes `all`.
  std::vector<std::string_view> all(argv, argv + argc);
  std::vector<std::string_view> args(all.begin() + 1, all.end());
  if (!ParseArguments(args, &index, &count)) {
    std::cerr << "usage: " << all[0] << " I N   (0 <= I < N, N >= 1)\n";
    return kUsageStatus;
  }
  absl::btree_set<std::pair<int, std::string>> targets;
  bool all_known = ReadTargets(&targets);
  size_t position = 0;
  for (const auto &[rank, label] : targets) {
    if (position++ % count == index) std::cout << label << "\n";
  }
  return all_known ? 0 : kUnknownSizeStatus;
}
