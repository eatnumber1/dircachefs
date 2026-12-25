// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/spinup_ratchet_judge.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/types/span.h"
#include "dcfs/status.h"

namespace dcfs {

std::string_view ReqName(Req req) {
  switch (req) {
    case Req::kReads:
      return "reads";
    case Req::kWrites:
      return "writes";
    case Req::kFlushes:
      return "flushes";
    case Req::kDiscards:
      return "discards";
  }
  return "";
}

bool Seen::AtLeast(const Seen &other) const {
  return reads >= other.reads && writes >= other.writes &&
         discards >= other.discards && flushes >= other.flushes;
}

uint64_t Seen::Of(Req req) const {
  switch (req) {
    case Req::kReads:
      return reads;
    case Req::kWrites:
      return writes;
    case Req::kFlushes:
      return flushes;
    case Req::kDiscards:
      return discards;
  }
  return 0;
}

std::string Seen::Words() const {
  return absl::StrCat("reads ", reads, " writes ", writes, " flushes ", flushes,
                      " discards ", discards);
}

Seen Minus(const Seen &after, const Seen &before) {
  return {.reads = after.reads - before.reads,
          .writes = after.writes - before.writes,
          .discards = after.discards - before.discards,
          .flushes = after.flushes - before.flushes};
}

Observed CountWindow(std::string_view name, Kind kind, End end,
                     const Seen &seen, std::string costs,
                     const Seen &sync_control, const Seen &unmount_control) {
  Observed observed = {.name = std::string(name),
                       .kind = kind,
                       .end = end,
                       .seen = seen,
                       .excess = seen,
                       .costs = std::move(costs)};
  const Seen &control = end == End::kSync ? sync_control : unmount_control;
  if (kind == Kind::kAsleep) {
    observed.excess_ok = seen.AtLeast(control);
    if (observed.excess_ok) observed.excess = Minus(seen, control);
  }
  return observed;
}

bool PlatformIsExact(std::string_view platform) { return platform == "uml-tt"; }

bool OpIsExact(std::string_view op) {
  // The operations whose calls the sources fix (the header of
  // guest/spinup_ratchet_nfs_test.cc says how).
  constexpr std::array<std::string_view, 5> kExact = {
      "ACCESS", "DELEGRETURN", "GETATTR", "LOOKUP", "STATFS"};
  return absl::c_linear_search(kExact, op);
}

namespace {

struct ParsedRow {
  std::string key;
  Row row;
};

constexpr std::array<std::string_view, 3> kPlatforms = {"uml-tt", "qemu",
                                                        "qemu-nfs"};
constexpr std::array<std::string_view, 3> kFilesystems = {"ext4", "xfs",
                                                          "btrfs"};
constexpr std::array<std::string_view, 3> kAtimes = {"relatime", "noatime",
                                                     "lazytime"};

absl::Status CheckField(std::string_view name,
                        absl::Span<const std::string_view> allowed,
                        std::string_view value, std::string_view line) {
  if (absl::c_linear_search(allowed, value)) return absl::OkStatus();
  return InvalidArgumentErrorBuilder()
         << "a row's " << name << " `" << value << "` is none of "
         << absl::StrJoin(allowed, ", ") << ": " << line
         << "; fix: spell it as the scenario names it, or delete the row";
}

// That a key is PLATFORM.FS.ATIME.WINDOW.KIND with a platform, a filesystem
// and an atime option the scenario runs: a misspelled one would never be
// judged, nor reported as unused.
absl::Status CheckKey(std::string_view key, std::string_view line) {
  constexpr size_t kKeyParts = 5;
  std::vector<std::string_view> parts = absl::StrSplit(key, '.');
  if (parts.size() != kKeyParts) {
    return InvalidArgumentErrorBuilder()
           << "a row's key is not PLATFORM.FS.ATIME.WINDOW.KIND: " << line;
  }
  if (absl::Status field = CheckField("platform", kPlatforms, parts[0], line);
      !field.ok()) {
    return field;
  }
  if (absl::Status field =
          CheckField("filesystem", kFilesystems, parts[1], line);
      !field.ok()) {
    return field;
  }
  return CheckField("atime option", kAtimes, parts[2], line);
}

// One line of the table that is not a comment or blank: `KEY COUNT`, then
// optionally ` | reason`.
absl::StatusOr<ParsedRow> ParseRow(std::string_view line) {
  std::vector<std::string_view> words =
      absl::StrSplit(line.substr(0, line.find(" | ")), ' ', absl::SkipEmpty());
  ParsedRow parsed;
  if (words.size() != 2 || !absl::SimpleAtoi(words[1], &parsed.row.count) ||
      parsed.row.count == 0) {
    return InvalidArgumentErrorBuilder()
           << "a row of the table is not `KEY COUNT` with COUNT above 0: "
           << line;
  }
  bool known = false;
  for (Req req : kReqs) {
    known = known || words[0].ends_with(absl::StrCat(".", ReqName(req)));
  }
  // `nfs-OP`: a call of the NFS client, spelled as mountstats has it.
  std::string_view kind = words[0].substr(words[0].rfind('.') + 1);
  std::string_view op = kind;
  bool is_op = absl::ConsumePrefix(&op, "nfs-");
  if (is_op) {
    known = !op.empty() && absl::c_all_of(op, [](char c) {
      return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    });
  }
  if (!known) {
    return InvalidArgumentErrorBuilder()
           << "a row's key does not end in a kind of request: " << line;
  }
  if (absl::Status key = CheckKey(words[0], line); !key.ok()) return key;
  std::string_view platform = words[0].substr(0, words[0].find('.'));
  bool exact = PlatformIsExact(platform) || (is_op && OpIsExact(op));
  if (!exact && parsed.row.count != 1) {
    return InvalidArgumentErrorBuilder()
           << "a row of platform " << platform << " has the count "
           << parsed.row.count
           << ", which nothing compares (only whether there are any requests "
              "of the kind or calls of the operation): "
           << line << "; fix: write `" << words[0] << " 1`";
  }
  parsed.key = std::string(words[0]);
  return parsed;
}

}  // namespace

absl::StatusOr<Table> ParseTable(std::string_view text) {
  Table rows;
  std::string last;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (line.empty() || line.front() == '#') continue;
    absl::StatusOr<ParsedRow> parsed = ParseRow(line);
    if (!parsed.ok()) return parsed.status();
    if (!last.empty() && parsed->key <= last) {
      return InvalidArgumentErrorBuilder()
             << "the rows are not in sorted order, with no duplicate, at: "
             << line;
    }
    last = parsed->key;
    rows.emplace(last, parsed->row);
  }
  return rows;
}

std::string RowText(std::string_view key, Req req, uint64_t count) {
  return absl::StrCat(key, ".", ReqName(req), " ", count);
}

std::string RowToWrite(std::string_view key, Req req, uint64_t got,
                       bool exact) {
  return RowText(key, req, exact ? got : 1);
}

std::string CheckFlushCost(const Seen &cost, const Seen &control) {
  if (cost == control) return "";
  return absl::StrCat(
      "flushing the backing disk's buffers cost ", cost.Words(),
      " where it costs a clean backing ", control.Words(),
      ": something was dirtied between the window's start quiescence and the "
      "flush, which wrote it where no window counts it; fix: find what ran "
      "in between (a late RELEASE of a backing descriptor, an inactivation "
      "left by the last window)");
}

namespace {

// What is wrong with `got` of a kind of the window `key` against its row's
// `want`: `kind` names it in the text, `row` is the row to write for `got`,
// `who` says what was seen.
std::string ProblemOf(std::string_view key, std::string_view kind,
                      std::string_view row, std::string_view who,
                      std::string_view over, uint64_t got, uint64_t want,
                      bool exact) {
  if (exact ? want == got : (want != 0) == (got != 0)) return "";
  bool worse = exact ? got > want : got != 0;
  std::string fix =
      worse ? "dcfs made a request on a disk that could be asleep: remove it "
              "(a row may not grow)"
            : absl::StrCat(
                  "dcfs does better than the table: lower the row to `", row,
                  "` (or delete it if 0) in "
                  "test/qemu/spinup_ratchet.txt");
  return absl::StrCat("window ", key, ": ", who, " saw ", got, " ", kind, over,
                      " where the table says ", want, "; fix: ", fix);
}

}  // namespace

std::string Problem(std::string_view key, Req req, uint64_t got, uint64_t want,
                    bool exact) {
  return ProblemOf(key, ReqName(req), RowText(key, req, got),
                   "the backing device", " over the control", got, want, exact);
}

std::string OpRowToWrite(std::string_view key, std::string_view op,
                         uint64_t got) {
  return absl::StrCat(key, ".nfs-", op, " ", OpIsExact(op) ? got : 1);
}

namespace {

// What a window shows of itself, judged or not.
void ShowWindow(std::string_view key, const Observed &window) {
  std::vector<std::string> op_words;
  for (const auto &[op, calls] : window.nfs_ops) {
    op_words.push_back(absl::StrCat(op, "=", calls));
  }
  absl::PrintF("SPINUP-WINDOW %s %s raw %s | excess %s%s | %s%s\n", key,
               window.kind == Kind::kAsleep ? "asleep" : "awake",
               window.seen.Words(), window.excess.Words(),
               window.excess_ok ? "" : " (BELOW THE CONTROL)", window.costs,
               op_words.empty()
                   ? ""
                   : absl::StrCat(" nfs[", absl::StrJoin(op_words, " "), "]"));
}

// The rows of the backing device's requests, against the window's.
void JudgeRequests(std::string_view key, bool exact, const Observed &window,
                   Table &table, std::vector<std::string> &problems) {
  for (Req req : kReqs) {
    uint64_t got = window.excess.Of(req);
    if (got != 0) {
      absl::PrintF("SPINUP-ROW %s\n", RowToWrite(key, req, got, exact));
    }
    uint64_t want = 0;
    auto row = table.find(absl::StrCat(key, ".", ReqName(req)));
    if (row != table.end()) {
      want = row->second.count;
      row->second.used = true;
    }
    std::string problem = Problem(key, req, got, want, exact);
    if (!problem.empty()) problems.push_back(std::move(problem));
  }
}

// The calls of the NFS client, by operation: those of the window, and those
// the table has a row for. Whether the window woke the disk or a call came.
void JudgeOps(std::string_view key, const Observed &window, Table &table,
              bool &woke, std::vector<std::string> &problems) {
  absl::btree_set<std::string> ops;
  for (const auto &[op, calls] : window.nfs_ops) ops.insert(op);
  std::string op_rows = absl::StrCat(key, ".nfs-");
  for (auto row = table.lower_bound(op_rows);
       row != table.end() && row->first.starts_with(op_rows); ++row) {
    ops.insert(row->first.substr(op_rows.size()));
  }
  for (const std::string &op : ops) {
    auto seen = window.nfs_ops.find(op);
    uint64_t got = seen == window.nfs_ops.end() ? 0 : seen->second;
    if (got != 0) {
      woke = true;
      absl::PrintF("SPINUP-ROW %s\n", OpRowToWrite(key, op, got));
    }
    uint64_t want = 0;
    auto row = table.find(absl::StrCat(op_rows, op));
    if (row != table.end()) {
      want = row->second.count;
      row->second.used = true;
    }
    std::string problem =
        ProblemOf(key, op, OpRowToWrite(key, op, got), "the NFS mount", "", got,
                  want, OpIsExact(op));
    if (!problem.empty()) problems.push_back(std::move(problem));
  }
}

}  // namespace

std::string JudgeWindow(std::string_view prefix, bool exact,
                        const Observed &window, Table &table,
                        int *absl_nonnull spinups) {
  std::string key = absl::StrCat(prefix, window.name);
  ShowWindow(key, window);
  if (window.kind != Kind::kAsleep) return "";
  if (!window.excess_ok) {
    return absl::StrCat(
        "window ", key, ": the backing device saw ", window.seen.Words(),
        ", less than the control's; fix: the control of this window is "
        "wrong, see CountWindow");
  }
  std::vector<std::string> problems;
  JudgeRequests(key, exact, window, table, problems);
  bool woke = window.excess.Total() != 0;
  JudgeOps(key, window, table, woke, problems);
  if (woke) ++*spinups;
  return absl::StrJoin(problems, "\n");
}

std::vector<std::string> Judge(std::string_view platform, std::string_view fs,
                               std::string_view atime,
                               const std::vector<Observed> &windows,
                               Table &table) {
  std::vector<std::string> problems;
  int spinups = 0;
  // In a UML guest in virtual time the requests of every window are the same
  // in every run, and the table's counts are compared whole. In a guest that
  // runs in real time the block layer merges adjacent requests as their timing
  // falls (one btrfs window wrote 5 requests in four runs and 7 in the fifth),
  // so only whether a window had any request of a kind is compared. A
  // sanitizer or coverage build runs only the QEMU targets.
  bool exact = PlatformIsExact(platform);
  std::string prefix = absl::StrCat(platform, ".", fs, ".", atime, ".");
  for (const Observed &window : windows) {
    std::string problem = JudgeWindow(prefix, exact, window, table, &spinups);
    if (!problem.empty()) problems.push_back(std::move(problem));
  }
  for (const auto &[key, row] : table) {
    if (key.starts_with(prefix) && !row.used) {
      problems.push_back(absl::StrCat("row ", key,
                                      " names no asleep window of the "
                                      "scenario; fix: delete it"));
    }
  }
  absl::PrintF("SPINUP-COUNT %s%d\n", prefix.c_str(), spinups);
  return problems;
}

absl::StatusOr<std::string> DiscardOptionInEffect(std::string_view mountinfo,
                                                  std::string_view mountpoint) {
  // A line is `ID PARENT MAJ:MIN ROOT MOUNTPOINT OPTIONS [FIELD...] - FSTYPE
  // SOURCE SUPER-OPTIONS`; the last mount at a path is the one in effect.
  std::vector<std::string_view> found;
  bool mounted = false;
  for (std::string_view line : absl::StrSplit(mountinfo, '\n')) {
    std::vector<std::string_view> words =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    constexpr size_t kMountpointAt = 4;
    if (words.size() <= kMountpointAt || words[kMountpointAt] != mountpoint) {
      continue;
    }
    size_t dash = 0;
    while (dash < words.size() && words[dash] != "-") ++dash;
    constexpr size_t kSuperOptionsAfterDash = 3;
    mounted = true;
    found.clear();
    if (dash + kSuperOptionsAfterDash < words.size()) {
      found = absl::StrSplit(words[dash + kSuperOptionsAfterDash], ',');
    }
  }
  if (!mounted) {
    return NotFoundErrorBuilder()
           << "no mount at " << mountpoint << " in mountinfo";
  }
  for (std::string_view option : found) {
    if (option == "discard" || option.starts_with("discard=")) {
      return std::string(option);
    }
  }
  return std::string();
}

}  // namespace dcfs
