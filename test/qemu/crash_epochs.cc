// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/crash_epochs.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_set.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"

namespace dcfs {

absl::StatusOr<std::vector<LogEntry>> ParseLogList(std::string_view text) {
  // "<index> <sector> <sectors> <flags>[ <mark>]".
  constexpr size_t kIndex = 0;
  constexpr size_t kSectors = 2;
  constexpr size_t kFlags = 3;
  constexpr size_t kMark = 4;
  constexpr size_t kFields = 5;
  std::vector<LogEntry> log;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, absl::MaxSplits(' ', kFields - 1));
    LogEntry entry;
    if (fields.size() < kMark ||
        !absl::SimpleAtoi(fields[kIndex], &entry.index) ||
        !absl::SimpleAtoi(fields[kSectors], &entry.sectors)) {
      return InternalErrorBuilder() << "no entry of a log: " << line;
    }
    std::vector<std::string_view> flags = absl::StrSplit(fields[kFlags], '|');
    entry.flush = absl::c_linear_search(flags, "FLUSH");
    entry.fua = absl::c_linear_search(flags, "FUA");
    entry.discard = absl::c_linear_search(flags, "DISCARD");
    if (fields.size() == kFields) entry.mark = std::string(fields[kMark]);
    log.push_back(std::move(entry));
  }
  return log;
}

namespace {

using Entries = std::vector<std::string>;

// Blocks [from, to) of a write.
struct Blocks {
  uint64_t from = 0;
  uint64_t to = 0;
};

// The parts of a write that land when it is torn: its first block, its first
// half, all but its last, its last, and all but its first. None for a write of
// one block, which is whole or not there.
std::vector<std::string> TornParts(const LogEntry &write,
                                   uint64_t block_sectors) {
  uint64_t blocks = write.sectors / block_sectors;
  if (blocks < 2) return {};
  auto landed = std::to_array<Blocks>({{.from = 0, .to = 1},
                                       {.from = 0, .to = blocks / 2},
                                       {.from = 0, .to = blocks - 1},
                                       {.from = blocks - 1, .to = blocks},
                                       {.from = 1, .to = blocks}});
  std::vector<std::string> parts;
  parts.reserve(landed.size());
  for (Blocks part : landed) {
    parts.push_back(absl::StrCat(write.index, ":", part.from * block_sectors,
                                 "-", part.to * block_sectors));
  }
  return parts;
}

class EpochStates {
 public:
  EpochStates(std::span<const LogEntry> log, uint64_t from, uint64_t to,
              const EpochLimits &limits)
      : limits_(limits), random_(limits.seed + from) {
    for (const LogEntry &entry : log) {
      if (entry.index < from || entry.index >= to) continue;
      if (entry.sectors == 0 || entry.discard || !entry.mark.empty()) continue;
      if (entry.fua) {
        fua_.push_back(absl::StrCat(entry.index));
      } else {
        ordinary_.push_back(entry);
      }
    }
  }

  CrashEpoch Take() {
    for (size_t taken = 1; taken <= fua_.size(); ++taken) {
      Add("fua",
          Entries(fua_.begin(), fua_.begin() + static_cast<ptrdiff_t>(taken)));
    }
    size_t torn = TakeTorn();
    bool exhaustive = Subsets() <= std::max(limits_.share, limits_.exhaustive);
    if (exhaustive) {
      TakeEverySubset();
    } else {
      TakeSomeSubsets();
    }
    return {.fua_writes = fua_.size(),
            .ordinary_writes = ordinary_.size(),
            .exhaustive = exhaustive,
            .torn = torn,
            .states = std::move(states_)};
  }

 private:
  // Once, if chosen twice in one way.
  void Add(std::string_view kind, Entries entries) {
    if (!seen_.insert(absl::StrCat(kind, " ", absl::StrJoin(entries, " ")))
             .second) {
      return;
    }
    states_.push_back(
        {.kind = std::string(kind), .entries = std::move(entries)});
  }

  // All FUA writes, and the ordinary ones for whose place `has` is true.
  template <typename Has>
  Entries With(const Has &has) const {
    Entries entries = fua_;
    for (size_t i = 0; i < ordinary_.size(); ++i) {
      if (has(i)) entries.push_back(absl::StrCat(ordinary_[i].index));
    }
    return entries;
  }

  // Each part of each write, with every other ordinary write or none.
  size_t TakeTorn() {
    size_t before = states_.size();
    size_t most = limits_.share / 2;
    for (size_t torn = 0; torn < ordinary_.size(); ++torn) {
      for (const std::string &part :
           TornParts(ordinary_[torn], limits_.block_sectors)) {
        for (bool others : {true, false}) {
          if (states_.size() - before >= most) return states_.size() - before;
          Entries entries = With([&](size_t i) { return others && i != torn; });
          entries.push_back(part);
          Add(others ? "tear" : "tearalone", std::move(entries));
        }
      }
    }
    return states_.size() - before;
  }

  // How many proper subsets that are not empty the ordinary writes have, or
  // more than any limit. The empty one is the last prefix of the FUA writes,
  // and all of them are there at the next FLUSH.
  size_t Subsets() const {
    constexpr size_t kMost = 32;
    if (ordinary_.size() < 2) return 0;
    return (size_t{1} << std::min(ordinary_.size(), kMost)) - 2;
  }

  void TakeEverySubset() {
    for (size_t mask = 1; mask <= Subsets(); ++mask) {
      Add("subset", With([mask](size_t i) { return (mask >> i) % 2 == 1; }));
    }
  }

  void TakeSomeSubsets() {
    for (bool lost : {true, false}) {
      for (size_t one = 0; one < ordinary_.size(); ++one) {
        if (states_.size() >= limits_.share) return;
        Add(lost ? "lose1" : "keep1",
            With([&](size_t i) { return (i == one) != lost; }));
      }
    }
    // chosen: a subset drawn twice is not taken twice, so a limit on the draws.
    constexpr size_t kDrawsOfAState = 50;
    constexpr double kHalf = 0.5;
    size_t draws = kDrawsOfAState * limits_.share;
    for (; draws > 0 && states_.size() < limits_.share; --draws) {
      Entries entries =
          With([this](size_t) { return absl::Bernoulli(random_, kHalf); });
      size_t kept = entries.size() - fua_.size();
      if (kept > 0 && kept < ordinary_.size()) {
        Add("random", std::move(entries));
      }
    }
  }

  EpochLimits limits_;
  std::mt19937_64 random_;
  Entries fua_;
  std::vector<LogEntry> ordinary_;
  absl::flat_hash_set<std::string> seen_;
  std::vector<CrashState> states_;
};

}  // namespace

CrashEpoch StatesOfEpoch(std::span<const LogEntry> log, uint64_t from,
                         uint64_t to, const EpochLimits &limits) {
  return EpochStates(log, from, to, limits).Take();
}

}  // namespace dcfs
