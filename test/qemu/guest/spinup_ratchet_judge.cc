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
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/types/span.h"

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

namespace {

struct ParsedRow {
  std::string key;
  Row row;
};

constexpr std::array<std::string_view, 2> kPlatforms = {"uml-tt", "qemu"};
constexpr std::array<std::string_view, 3> kFilesystems = {"ext4", "xfs",
                                                          "btrfs"};
constexpr std::array<std::string_view, 3> kAtimes = {"relatime", "noatime",
                                                     "lazytime"};

absl::Status CheckField(std::string_view name,
                        absl::Span<const std::string_view> allowed,
                        std::string_view value, std::string_view line) {
  if (absl::c_linear_search(allowed, value)) return absl::OkStatus();
  return absl::InvalidArgumentError(absl::StrCat(
      "a row's ", name, " `", value, "` is none of ",
      absl::StrJoin(allowed, ", "), ": ", line,
      "; fix: spell it as the scenario names it, or delete the row"));
}

// That a key is PLATFORM.FS.ATIME.WINDOW.KIND with a platform, a filesystem
// and an atime option the scenario runs: a misspelled one would never be
// judged, nor reported as unused.
absl::Status CheckKey(std::string_view key, std::string_view line) {
  constexpr size_t kKeyParts = 5;
  std::vector<std::string_view> parts = absl::StrSplit(key, '.');
  if (parts.size() != kKeyParts) {
    return absl::InvalidArgumentError(absl::StrCat(
        "a row's key is not PLATFORM.FS.ATIME.WINDOW.KIND: ", line));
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
    return absl::InvalidArgumentError(absl::StrCat(
        "a row of the table is not `KEY COUNT` with COUNT above 0: ", line));
  }
  bool known = false;
  for (Req req : kReqs) {
    known = known || words[0].ends_with(absl::StrCat(".", ReqName(req)));
  }
  if (!known) {
    return absl::InvalidArgumentError(
        absl::StrCat("a row's key does not end in a kind of request: ", line));
  }
  if (absl::Status key = CheckKey(words[0], line); !key.ok()) return key;
  std::string_view platform = words[0].substr(0, words[0].find('.'));
  if (!PlatformIsExact(platform) && parsed.row.count != 1) {
    return absl::InvalidArgumentError(absl::StrCat(
        "a row of platform ", platform, " has the count ", parsed.row.count,
        ", which nothing compares (only whether there are any requests of "
        "the kind): ",
        line, "; fix: write `", words[0], " 1`"));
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
      return absl::InvalidArgumentError(absl::StrCat(
          "the rows are not in sorted order, with no duplicate, at: ", line));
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

std::string Problem(std::string_view key, Req req, uint64_t got, uint64_t want,
                    bool exact) {
  if (exact ? want == got : (want != 0) == (got != 0)) return "";
  bool worse = exact ? got > want : got != 0;
  std::string fix =
      worse
          ? "dcfs made a request on a disk that could be asleep: remove it "
            "(a row may not grow)"
          : absl::StrCat("dcfs does better than the table: lower the row to `",
                         RowText(key, req, got),
                         "` (or delete it if 0) in "
                         "test/qemu/spinup_ratchet.txt");
  return absl::StrCat("window ", key, ": the backing device saw ", got, " ",
                      ReqName(req), " over the control where the table says ",
                      want, "; fix: ", fix);
}

std::string JudgeWindow(std::string_view prefix, bool exact,
                        const Observed &window, Table &table, int *spinups) {
  std::string key = absl::StrCat(prefix, window.name);
  std::printf("SPINUP-WINDOW %s %s raw %s | excess %s%s | %s\n", key.c_str(),
              window.kind == Kind::kAsleep ? "asleep" : "awake",
              window.seen.Words().c_str(), window.excess.Words().c_str(),
              window.excess_ok ? "" : " (BELOW THE CONTROL)",
              window.costs.c_str());
  if (window.kind != Kind::kAsleep) return "";
  if (!window.excess_ok) {
    return absl::StrCat(
        "window ", key, ": the backing device saw ", window.seen.Words(),
        ", less than the control's; fix: the control of this window is "
        "wrong, see CountWindow");
  }
  if (window.excess.Total() != 0) ++*spinups;
  std::vector<std::string> problems;
  for (Req req : kReqs) {
    uint64_t got = window.excess.Of(req);
    if (got != 0) {
      std::printf("SPINUP-ROW %s\n", RowToWrite(key, req, got, exact).c_str());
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
  std::printf("SPINUP-COUNT %s%d\n", prefix.c_str(), spinups);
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
    return absl::NotFoundError(
        absl::StrCat("no mount at ", mountpoint, " in mountinfo"));
  }
  for (std::string_view option : found) {
    if (option == "discard" || option.starts_with("discard=")) {
      return std::string(option);
    }
  }
  return std::string();
}

}  // namespace dcfs
