// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The totals of the crash states guest/sqlite_durability.sh judged. The guest
// judges several states at once, each worker appending one line per state to
// its own results file; the totals are computed from all the files afterwards,
// so that no counter is shared between the workers and the totals do not
// depend on how the states were divided among them or in what order.
//
// A results line is the tab-separated fields of StateResult, in its order.
#ifndef DCFS_TEST_QEMU_JUDGE_SUMMARY_H_
#define DCFS_TEST_QEMU_JUDGE_SUMMARY_H_

#include <cstdint>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

struct StateResult {
  // The state's place in the replay (distinct per state).
  int64_t sequence = 0;
  std::string name;
  // ok: the recovered database is the state after commit `best` (the last
  // commit that leaves it, `first` the first) and `best` is at least the
  // bound; lost: it is, but `best` is below the bound; none: it is the state
  // after no commit; nomount: the state does not mount; noopen: the database
  // does not open; error: the state could not be replayed.
  std::string outcome;
  // -1 for "-": no state.
  int64_t best = -1;
  int64_t first = -1;
  // The lowest commit the state may recover to.
  int64_t bound = 0;
  // The last commit of an operation done before the crash.
  int64_t acked = 0;
  // The last commit the crash point allows.
  int64_t upper = 0;
  // Whether the state is of an epoch of the script, not of the unmount's.
  bool in_script = false;
  std::string fingerprint;
  // crash_states wal-info of the recovered WAL, or "-".
  std::string info;
  // The log entries replayed.
  std::string entries;
  // Why a state did not mount or open, on one line.
  std::string detail;
};

absl::StatusOr<StateResult> ParseStateResult(std::string_view line);

struct JudgeSummary {
  int64_t states = 0;
  // States that mounted nowhere, opened as no database, recovered to no
  // state or below the bound, or past the crash point.
  int64_t violations = 0;
  // States that recovered below the last commit of a completed operation.
  int64_t lost_acked = 0;
  // The smallest best - bound of the states that met their bound; empty if
  // none did.
  std::string min_margin;
  int64_t reach_beyond = 0;
  int64_t reach_gap = 0;
  int64_t reach_gap_script = 0;
  // The note of the first (by sequence) in-script state with a gap.
  std::string reach_example;
  // Recovered commit (-1: no state) to the number of states that recovered it.
  absl::btree_map<int64_t, int64_t> recovered;
  // The recovered commit of the state named "full-log", if it was judged
  // (mounted, opened and recovered): "none" if it recovered no state; "" if
  // there is no such state or it was not judged.
  std::string full_log;
};

// The totals of `results`. A line that did not parse (`bad_lines` of them) and
// a count of states other than `expected_states` (the replay's own count of
// the states it took) are violations.
JudgeSummary Summarize(const std::vector<StateResult> &results,
                       int64_t expected_states, int64_t bad_lines);

// The SQLITE-DURABILITY lines the guest prints for the totals: the recovered
// histogram, the reach counts and the example if there is one.
std::vector<std::string> SummaryLines(const JudgeSummary &summary);

// The "TEST <name> FAIL (<why>)" line of each state that violates the
// model, in sequence order.
std::vector<std::string> FailureLines(std::vector<StateResult> results);

// The entries [from, to) of `listing` (crash_states log-list's output), one
// line each after a heading line, then a line for each pair of them that write
// a common sector, for a failure's report to print beside the states' own
// lines (each names its entries by index).
std::vector<std::string> EntryLines(std::string_view listing, int64_t from,
                                    int64_t to);

// Shell assignments (STATES, VIOLATIONS, LOST_ACKED, DISTINCT, MIN_MARGIN,
// REACH_BEYOND, REACH_GAP, REACH_GAP_SCRIPT, REACH_EXAMPLE, FULL), one per
// line, each text value single-quoted.
std::string ShellAssignments(const JudgeSummary &summary);

// The program: `failures-with-entries ENTRIES FROM TO RESULTS...` prints the
// FAIL line of each violating state of the files (a line that does not parse
// is a FAIL line of its own) and, only if there is one, the entries [FROM, TO)
// of the log-list output in the file ENTRIES after them, with the pairs of
// them that write a common sector; and `totals VARIABLES EXPECTED RESULTS...`
// prints the FAIL line of a count of states other than EXPECTED, then the
// totals' lines, and writes the shell assignments to VARIABLES. Output on
// `out`; 1, and the reason on `err`, for a file that cannot be read or written
// or for arguments that are no command.
int RunJudgeSummary(const std::vector<std::string> &args, std::ostream &out,
                    std::ostream &err);

}  // namespace dcfs

#endif  // DCFS_TEST_QEMU_JUDGE_SUMMARY_H_
