// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/selection.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/fixed_array.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "tools/mutation/equivalent.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/sha256.h"

namespace dcfs {
namespace {

std::string Rank(int seed, const Mutant &mutant) {
  return Sha256Hex(absl::StrCat(seed, ":", mutant.key, "#", mutant.nth));
}

// No operator is always the first of the turn.
std::string OperatorRank(int seed, const Mutant &mutant) {
  return Sha256Hex(absl::StrCat(seed, ":", mutant.file, ":", mutant.function,
                                ":", mutant.operator_name));
}

// The mutants with the operators taking turns.
std::vector<PlannedMutant> InTurns(std::span<const PlannedMutant> mutants,
                                   int seed) {
  struct Ranked {
    std::string rank;
    const PlannedMutant &planned;
  };
  absl::btree_map<std::string_view, std::vector<Ranked>> by_operator;
  for (const PlannedMutant &planned : mutants) {
    by_operator[planned.mutant.operator_name].push_back(
        {.rank = Rank(seed, planned.mutant), .planned = planned});
  }
  // The place of each: its turn, then its operator's rank.
  absl::btree_map<std::pair<size_t, std::string>, const PlannedMutant &> order;
  for (auto &[name, ranked] : by_operator) {
    std::string operator_rank =
        OperatorRank(seed, ranked.front().planned.mutant);
    absl::FixedArray<size_t> sorted(ranked.size());
    absl::c_iota(sorted, size_t{0});
    absl::c_stable_sort(sorted, [&](size_t a, size_t b) {
      return ranked[a].rank < ranked[b].rank;
    });
    for (size_t turn = 0; turn < sorted.size(); ++turn) {
      order.emplace(std::pair(turn, operator_rank),
                    ranked[sorted[turn]].planned);
    }
  }
  std::vector<PlannedMutant> out;
  out.reserve(mutants.size());
  for (const auto &[place, planned] : order) out.push_back(planned);
  return out;
}

std::vector<PlannedMutant> OnePerLine(std::span<const PlannedMutant> mutants,
                                      int seed) {
  absl::btree_map<std::pair<std::string_view, int>,
                  std::pair<std::string, const PlannedMutant *>>
      best;
  for (const PlannedMutant &planned : mutants) {
    std::pair candidate(Rank(seed, planned.mutant), &planned);
    auto [at, added] = best.try_emplace(
        std::pair(std::string_view(planned.mutant.file), planned.mutant.line),
        candidate);
    if (!added && candidate.first < at->second.first) at->second = candidate;
  }
  std::vector<PlannedMutant> out;
  out.reserve(best.size());
  for (const auto &[line, ranked] : best) out.push_back(*ranked.second);
  return out;
}

}  // namespace

absl::StatusOr<PartOf> ParsePart(std::string_view text) {
  std::vector<std::string_view> numbers = absl::StrSplit(text, '/');
  PartOf part;
  if (numbers.size() != 2 || !absl::SimpleAtoi(numbers[0], &part.part) ||
      !absl::SimpleAtoi(numbers[1], &part.count) || part.part < 1 ||
      part.part > part.count) {
    return InvalidArgumentErrorBuilder()
           << "wants K/N with 1 <= K <= N, not `" << text << "`";
  }
  return part;
}

void SortBySource(std::vector<PlannedMutant> &mutants) {
  absl::c_stable_sort(
      mutants, [](const PlannedMutant &a, const PlannedMutant &b) {
        return std::tie(a.mutant.file, a.mutant.start, a.mutant.end) <
               std::tie(b.mutant.file, b.mutant.start, b.mutant.end);
      });
}

std::vector<PlannedMutant> SampleMutants(std::span<const PlannedMutant> mutants,
                                         int seed,
                                         std::optional<size_t> per_function) {
  std::vector<PlannedMutant> kept = OnePerLine(mutants, seed);
  if (per_function.has_value()) {
    absl::btree_map<std::pair<std::string, std::string>,
                    std::vector<PlannedMutant>>
        by_function;
    for (PlannedMutant &planned : kept) {
      std::pair where(planned.mutant.file, planned.mutant.function);
      by_function[where].push_back(std::move(planned));
    }
    kept.clear();
    for (const auto &[where, some] : by_function) {
      absl::c_move(TakeInTurns(some, *per_function, seed),
                   std::back_inserter(kept));
    }
  }
  SortBySource(kept);
  return kept;
}

std::vector<PlannedMutant> TakeInTurns(std::span<const PlannedMutant> mutants,
                                       size_t count, int seed) {
  std::vector<PlannedMutant> taken = InTurns(mutants, seed);
  taken.resize(std::min(count, taken.size()));
  SortBySource(taken);
  return taken;
}

int GroupOf(const PlannedMutant &planned, int groups) {
  constexpr int kHexBase = 16;
  constexpr int kTen = 10;  // the value of `a`
  int remainder = 0;
  for (char digit : Sha256Hex(planned.mutant.key)) {
    int value = absl::ascii_isdigit(static_cast<unsigned char>(digit))
                    ? digit - '0'
                    : digit - 'a' + kTen;
    remainder = ((remainder * kHexBase) + value) % groups;
  }
  return remainder + 1;
}

absl::StatusOr<std::vector<PlannedMutant>> MutantsOfGroup(
    std::span<const PlannedMutant> found,
    std::span<const EquivalentMutant> entries, PartOf group) {
  absl::btree_set<MutantIdentity> identities;
  for (const PlannedMutant &planned : found) {
    if (!identities.insert(IdentityOf(planned)).second) {
      return InternalErrorBuilder()
             << "two mutants have the key `" << planned.mutant.key
             << "` and the nth " << planned.mutant.nth;
    }
  }
  SplitMutants split = SplitEquivalents(found, entries);
  std::vector<PlannedMutant> mine;
  for (std::vector<PlannedMutant> *some : {&split.live, &split.suppressed}) {
    for (PlannedMutant &planned : *some) {
      if (GroupOf(planned, group.count) != group.part) continue;
      mine.push_back(std::move(planned));
    }
  }
  SortBySource(mine);
  return mine;
}

ChangedSelection SelectChanged(std::span<const PlannedMutant> found,
                               std::span<const EquivalentMutant> entries,
                               int seed, std::optional<size_t> budget) {
  auto [live, suppressed] = SplitEquivalents(found, entries);
  if (!budget.has_value()) {
    SortBySource(live);
    return {.chosen = std::move(live), .suppressed = std::move(suppressed)};
  }
  // The equivalent ones are out first, so that they take no line of a live one.
  std::vector<PlannedMutant> sampled = SampleMutants(live, seed, std::nullopt);
  std::vector<PlannedMutant> chosen = TakeInTurns(sampled, *budget, seed);
  size_t not_run = sampled.size() - chosen.size();
  return {.chosen = std::move(chosen),
          .suppressed = std::move(suppressed),
          .not_run = not_run};
}

std::vector<PlannedMutant> ShardOf(std::span<const PlannedMutant> mutants,
                                   PartOf shard) {
  std::vector<PlannedMutant> ordered(mutants.begin(), mutants.end());
  absl::c_stable_sort(ordered,
                      [](const PlannedMutant &a, const PlannedMutant &b) {
                        return a.id < b.id;
                      });
  auto part = static_cast<size_t>(shard.part);
  auto count = static_cast<size_t>(shard.count);
  bool dealt = absl::c_any_of(ordered, [](const PlannedMutant &planned) {
    return planned.language == MutantLanguage::kTla;
  });
  std::vector<PlannedMutant> mine;
  for (size_t i = 0; i < ordered.size(); ++i) {
    bool is_mine = dealt ? i % count == part - 1
                         : i >= (part - 1) * ordered.size() / count &&
                               i < part * ordered.size() / count;
    if (is_mine) mine.push_back(std::move(ordered[i]));
  }
  return mine;
}

void NumberMutants(std::span<PlannedMutant> mutants) {
  int id = 0;
  for (PlannedMutant &planned : mutants) planned.id = ++id;
}

}  // namespace dcfs
