// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/judge_summary.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace dcfs {
namespace {

bool Judged(const StateResult &result) {
  return result.outcome == Outcome::kAllowed ||
         result.outcome == Outcome::kLost ||
         result.outcome == Outcome::kNoState;
}

// The value of `key=` among the words of crash_states wal-info's line; 0 for
// a state without a WAL.
int64_t InfoField(std::string_view info, std::string_view key) {
  for (std::string_view word : absl::StrSplit(info, ' ')) {
    int64_t value = 0;
    if (absl::ConsumePrefix(&word, key) && absl::ConsumePrefix(&word, "=") &&
        absl::SimpleAtoi(word, &value)) {
      return value;
    }
  }
  return 0;
}

// The frames of this WAL generation past the recovered ones, and of them
// those after a frame that did not land.
int64_t Beyond(const StateResult &result) {
  return InfoField(result.info, "beyond");
}
int64_t Gap(const StateResult &result) {
  return InfoField(result.info, "aftergap");
}

std::string CommitName(std::optional<int64_t> commit) {
  return commit.has_value() ? absl::StrCat(*commit) : "none";
}

// The text the totals print for the first state with a gap.
std::string Example(const StateResult &result) {
  return absl::StrCat(result.name, ": recovered commit ",
                      CommitName(result.last), " (", result.info,
                      "); entries: ", result.entries);
}

}  // namespace

std::string Violation(const StateResult &result) {
  std::string entries = absl::StrCat("; entries: ", result.entries);
  switch (result.outcome) {
    case Outcome::kNoMount:
      return absl::StrCat("the crash state does not mount: ", result.detail,
                          entries);
    case Outcome::kNoDatabase:
      return absl::StrCat(
          "the database does not open as a database: ", result.detail, entries);
    case Outcome::kError:
      return absl::StrCat("the crash state was not made: ", result.detail,
                          entries);
    case Outcome::kLost:
      return absl::StrCat(
          "an acknowledged synced commit was lost: recovered the state after "
          "commit ",
          CommitName(result.last), ", the bound is ", result.bound, entries);
    case Outcome::kNoState:
      return absl::StrCat("the recovered database (", result.info,
                          ") is the state after no commit: a commit survived "
                          "an earlier lost one",
                          entries);
    case Outcome::kAllowed:
      break;
  }
  if (result.first <= result.upper) return "";
  return absl::StrCat("recovered the state after commit ",
                      CommitName(result.first),
                      " (or a later one alike), past the last the crash point "
                      "allows (",
                      result.upper, "): a replay bug", entries);
}

namespace {

void CountReach(const StateResult &result, JudgeSummary &summary) {
  if (!Judged(result) || Beyond(result) <= 0) return;
  ++summary.reach_beyond;
  if (Gap(result) <= 0) return;
  ++summary.reach_gap;
  if (!result.in_script) return;
  ++summary.reach_gap_script;
  if (summary.reach_example.empty()) summary.reach_example = Example(result);
}

void CountMargin(const StateResult &result, JudgeSummary &summary) {
  if (result.outcome != Outcome::kAllowed || !result.last.has_value()) return;
  if (*result.last < result.acked) ++summary.lost_acked;
  int64_t margin = *result.last - result.bound;
  summary.min_margin = std::min(summary.min_margin.value_or(margin), margin);
}

}  // namespace

JudgeSummary Summarize(const std::vector<StateResult> &results) {
  JudgeSummary summary;
  for (const StateResult &result : results) {
    ++summary.states;
    if (!Violation(result).empty()) ++summary.violations;
    CountReach(result, summary);
    CountMargin(result, summary);
    if (Judged(result)) ++summary.recovered[result.last];
  }
  return summary;
}

std::vector<std::string> SummaryLines(const JudgeSummary &summary) {
  std::vector<std::string> histogram;
  histogram.reserve(summary.recovered.size());
  for (const auto &[commit, states] : summary.recovered) {
    histogram.push_back(absl::StrCat(CommitName(commit), ":", states));
  }
  std::vector<std::string> lines = {
      absl::StrCat("recovered (commit: states): ",
                   absl::StrJoin(histogram, " ")),
      absl::StrCat("reach: ", summary.reach_beyond,
                   " states with this generation's frames past the recovered "
                   "ones, ",
                   summary.reach_gap,
                   " with one after a frame that did not land, ",
                   summary.reach_gap_script,
                   " of them in the script's epochs (ending before the cut "
                   "mark)")};
  if (!summary.reach_example.empty()) {
    lines.push_back(absl::StrCat("reach example: ", summary.reach_example));
  }
  return lines;
}

namespace {

// The fields of a line of crash_states log-list.
constexpr size_t kIndexField = 0;
constexpr size_t kSectorField = 1;
constexpr size_t kSectorsField = 2;
constexpr size_t kFlagsField = 3;
constexpr size_t kListingFields = 4;

// One line of crash_states log-list that writes sectors.
struct ListedWrite {
  int64_t index = 0;
  int64_t sector = 0;
  int64_t sectors = 0;
  std::string flags;
};

// The entries [from, to) of a listing: their lines, those that write
// sectors, and the indices of those with a FLUSH.
struct Listing {
  std::vector<std::string> lines;
  std::vector<ListedWrite> writes;
  std::vector<int64_t> flushes;
};

// Whether the line's fields name a write of sectors (not a MARK or a
// DISCARD) and, if so, what it writes.
bool ParseWrite(const std::vector<std::string_view> &fields,
                ListedWrite &write) {
  return absl::SimpleAtoi(fields[kSectorField], &write.sector) &&
         absl::SimpleAtoi(fields[kSectorsField], &write.sectors) &&
         write.sectors > 0 && !absl::StrContains(write.flags, "MARK") &&
         !absl::StrContains(write.flags, "DISCARD");
}

Listing ParseListing(std::string_view listing, int64_t from, int64_t to) {
  Listing parsed;
  for (std::string_view line : absl::StrSplit(listing, '\n')) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    ListedWrite write;
    if (fields.size() < kListingFields ||
        !absl::SimpleAtoi(fields[kIndexField], &write.index) ||
        write.index < from || write.index >= to) {
      continue;
    }
    parsed.lines.push_back(absl::StrCat("  ", line));
    write.flags = std::string(fields[kFlagsField]);
    if (absl::StrContains(write.flags, "FLUSH")) {
      parsed.flushes.push_back(write.index);
    }
    if (ParseWrite(fields, write)) parsed.writes.push_back(write);
  }
  return parsed;
}

// Whether the log order of two writes that share a sector, `a` the earlier,
// is not the order they completed in. dm-log-writes logs a FUA write (with a
// FLUSH or without) when it completes and an ordinary one at the next FLUSH,
// so it is not, unless the ordinary one is the earlier and a FLUSH is logged
// between them: it was logged before that FLUSH, so it completed before it,
// and the FUA write after it.
bool Marked(const ListedWrite &a, const ListedWrite &b,
            const std::vector<int64_t> &flushes) {
  bool a_fua = absl::StrContains(a.flags, "FUA");
  bool b_fua = absl::StrContains(b.flags, "FUA");
  bool flush_between = absl::c_any_of(flushes, [&](int64_t flush) {
    return flush > a.index && flush < b.index;
  });
  return a_fua != b_fua && (a_fua || !flush_between);
}

std::string OverlapLine(const ListedWrite &a, const ListedWrite &b, int64_t low,
                        int64_t high, bool marked) {
  return absl::StrCat(
      "overlap: entry ", a.index, " (", a.flags, ") and entry ", b.index, " (",
      b.flags, ") both write sectors [", low, ", ", high, ")",
      marked ? ": a FUA write and an ordinary one, whose log order is not "
               "their completion order"
             : "");
}

// A line for each pair of writes that share a sector: every marked pair, the
// others up to kMaxPairs, then a count.
std::vector<std::string> OverlapLines(const Listing &listing) {
  constexpr size_t kMaxPairs = 64;
  std::vector<std::string> lines;
  size_t unmarked = 0;
  size_t not_shown = 0;
  const std::vector<ListedWrite> &writes = listing.writes;
  for (size_t i = 0; i < writes.size(); ++i) {
    for (size_t j = i + 1; j < writes.size(); ++j) {
      int64_t low = std::max(writes[i].sector, writes[j].sector);
      int64_t high = std::min(writes[i].sector + writes[i].sectors,
                              writes[j].sector + writes[j].sectors);
      if (low >= high) continue;
      bool marked = Marked(writes[i], writes[j], listing.flushes);
      if (!marked && ++unmarked > kMaxPairs) {
        ++not_shown;
      } else {
        lines.push_back(OverlapLine(writes[i], writes[j], low, high, marked));
      }
    }
  }
  if (not_shown > 0) {
    lines.push_back(absl::StrCat(not_shown,
                                 " more overlapping pairs, none of them a FUA "
                                 "write and an ordinary one, not shown"));
  }
  return lines;
}

}  // namespace

std::vector<std::string> EntryLines(std::string_view listing, int64_t from,
                                    int64_t to) {
  Listing parsed = ParseListing(listing, from, to);
  std::vector<std::string> lines = {
      absl::StrCat("entries [", from, ", ", to,
                   ") of the log (index sector sectors flags [mark]):")};
  lines.insert(lines.end(), parsed.lines.begin(), parsed.lines.end());
  std::vector<std::string> overlaps = OverlapLines(parsed);
  lines.insert(lines.end(), overlaps.begin(), overlaps.end());
  return lines;
}

}  // namespace dcfs
