// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The verdicts on the crash states that guest/sqlite_durability_test.cc judges:
// what of them violates the model, and their totals.
#ifndef DCFS_TEST_QEMU_JUDGE_SUMMARY_H_
#define DCFS_TEST_QEMU_JUDGE_SUMMARY_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"

namespace dcfs {

// What became of a crash state.
enum class Outcome {
  // The recovered database is the state after commit `last` (the last commit
  // that leaves it, `first` the first), and `last` is at least the bound.
  kAllowed,
  // It is, but `last` is below the bound.
  kLost,
  // It is the state after no commit.
  kNoState,
  // The filesystem does not mount, or the database does not open.
  kNoMount,
  kNoDatabase,
  // The state could not be made.
  kError,
};

struct StateResult {
  std::string name;
  Outcome outcome = Outcome::kError;
  // Of kAllowed and kLost.
  std::optional<int64_t> first;
  std::optional<int64_t> last;
  // The lowest commit the state may recover to.
  int64_t bound = 0;
  // The last commit of an operation done before the crash.
  int64_t acked = 0;
  // The last commit the crash point allows.
  int64_t upper = 0;
  // Whether the state is of an epoch of the script, not of the unmount's.
  bool in_script = false;
  // `crash_states wal-info` of the WAL that the state has, empty if none.
  std::string info;
  // The log entries replayed.
  std::string entries;
  // Why the state was not judged.
  std::string detail;
};

struct JudgeSummary {
  int64_t states = 0;
  int64_t violations = 0;
  // States that recovered below the last commit of a completed operation.
  int64_t lost_acked = 0;
  // The smallest last - bound of the states that met their bound.
  std::optional<int64_t> min_margin;
  int64_t reach_beyond = 0;
  int64_t reach_gap = 0;
  int64_t reach_gap_script = 0;
  // The note of the first in-script state with a gap.
  std::string reach_example;
  // Recovered commit (none: no state) to the number of states that recovered
  // it.
  absl::btree_map<std::optional<int64_t>, int64_t> recovered;
};

// Why the state violates the model; empty if it does not.
std::string Violation(const StateResult &result);

JudgeSummary Summarize(const std::vector<StateResult> &results);

// The totals for the log: the recovered histogram, the reach counts and the
// example if there is one.
std::vector<std::string> SummaryLines(const JudgeSummary &summary);

// The entries [from, to) of `listing` (crash_states log-list's output), one
// line each after a heading line, then a line for each pair of them that write
// a common sector: what a failure's report shows beside the state, which names
// its entries by index.
std::vector<std::string> EntryLines(std::string_view listing, int64_t from,
                                    int64_t to);

}  // namespace dcfs

#endif  // DCFS_TEST_QEMU_JUDGE_SUMMARY_H_
