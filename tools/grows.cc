// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/grows.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "tools/command_runner.h"

namespace dcfs {
namespace {

// The most columns of `bars:N`'s N: a list of more key fields than a row has
// is not a list this check knows.
constexpr int kMostKeyFields = 9;
// The characters of `YYYY-MM-DD`, and where its dashes are.
constexpr std::size_t kDateLength = 10;
constexpr std::size_t kFirstDash = 4;
constexpr std::size_t kSecondDash = 7;
// The tokens `git diff-tree --name-status -z` prints for a file, and for a
// rename.
constexpr std::size_t kPlainTokens = 2;
constexpr std::size_t kRenameTokens = 3;
// The fields `PATH|FUNCTION|CHECK|COUNT` has at least.
constexpr std::size_t kBarCountFields = 4;
// A row's group is its path and the rest of its key, joined by this byte.
constexpr std::string_view kGroupSeparator = "\x1f";

// A row of a ratchet: `path` is the part a rename of a file renames.
struct ListRow {
  std::string path = {};
  std::string rest = {};
  std::int64_t weight = 1;
  std::string text;
};

struct ParsedRows {
  std::vector<ListRow> rows;
  std::vector<std::string> bad;  // `line N: TEXT`, for a row of no format
};

std::vector<std::string> Words(std::string_view line) {
  return absl::StrSplit(line, absl::ByAsciiWhitespace(), absl::SkipEmpty());
}

// The row of `line` in `marker`'s format (never kNotRatchet), or none when it
// is not of it.
std::optional<ListRow> ReadRow(const ShrinkMarker &marker,
                               std::string_view line) {
  ListRow row = {.text = std::string(line)};
  if (marker.format == ListFormat::kLines) {
    row.path = std::string(line);
    return row;
  }
  if (marker.format == ListFormat::kWord) {
    row.path = Words(line).front();
    return row;
  }
  if (marker.format == ListFormat::kCount) {
    std::vector<std::string> words = Words(line);
    if (words.size() < 2 || !absl::SimpleAtoi(words[1], &row.weight) ||
        row.weight < 0) {
      return std::nullopt;
    }
    row.path = words[0];
    return row;
  }
  std::vector<std::string_view> fields = absl::StrSplit(line, '|');
  row.path = std::string(absl::StripAsciiWhitespace(fields.front()));
  if (marker.format == ListFormat::kBarCount) {
    if (fields.size() < kBarCountFields ||
        !absl::SimpleAtoi(absl::StripAsciiWhitespace(fields.back()),
                          &row.weight) ||
        row.weight < 0) {
      return std::nullopt;
    }
    row.rest =
        std::string(absl::StripAsciiWhitespace(fields[fields.size() - 2]));
    return row;
  }
  // kBars
  if (fields.size() < static_cast<std::size_t>(marker.key_fields)) {
    return std::nullopt;
  }
  std::vector<std::string_view> rest;
  for (size_t at = 1; std::cmp_less(at, marker.key_fields); ++at) {
    rest.push_back(absl::StripAsciiWhitespace(fields[at]));
  }
  row.rest = absl::StrJoin(rest, "|");
  return row;
}

ParsedRows ParseRows(std::string_view contents, const ShrinkMarker &marker) {
  ParsedRows parsed;
  int number = 0;
  for (std::string_view raw : absl::StrSplit(contents, '\n')) {
    ++number;
    std::string_view line = absl::StripTrailingAsciiWhitespace(raw);
    if (line.empty() || line.front() == '#') continue;
    if (!marker.prefix.empty() && !absl::StartsWith(line, marker.prefix)) {
      continue;
    }
    if (std::optional<ListRow> row = ReadRow(marker, line)) {
      parsed.rows.push_back(*std::move(row));
    } else {
      parsed.bad.push_back(absl::StrCat("line ", number, ": ", line));
    }
  }
  return parsed;
}

struct Group {
  std::string name = {};  // for the report
  std::int64_t weight = 0;
  std::vector<std::string> texts;
};

// The rows grouped by what growth is measured per (a path, and the rest of the
// entry's key), with the paths a commit renames mapped to their new names.
absl::btree_map<std::string, Group> Grouped(const std::vector<ListRow> &rows,
                                            const Renames &renames) {
  absl::btree_map<std::string, Group> groups;
  for (const ListRow &row : rows) {
    auto renamed = renames.find(row.path);
    const std::string &path =
        renamed == renames.end() ? row.path : renamed->second;
    Group &group = groups[absl::StrCat(path, kGroupSeparator, row.rest)];
    group.name = row.rest.empty() ? path : absl::StrCat(path, " ", row.rest);
    group.weight += row.weight;
    group.texts.push_back(row.text);
  }
  return groups;
}

GrowsFinding Finding(GrowsFindingKind kind, std::string_view list,
                     std::string entry) {
  return {.kind = kind, .list = std::string(list), .entry = std::move(entry)};
}

// The problem a `Grows:` trailer has, or empty when it can waive. A list that
// needs russ's approval takes only `russ DATE Fnnnn`, with the row at the
// commit holding his quoted words.
std::string WaiverProblem(const GrowsWaiver &waiver, bool needs_russ,
                          const CitedRows &rows) {
  if (waiver.reason.empty()) return "gives no reason";
  if (waiver.too_long) {
    return absl::StrCat("is over ", kGrowsLineColumns, " columns");
  }
  if (!needs_russ) return "";
  std::optional<RussCitation> cited = ParseRussCitation(waiver.reason);
  if (!cited.has_value()) {
    return "needs russ's approval, cited: russ YYYY-MM-DD Fnnnn (a followups "
           "row with his words)";
  }
  auto row = rows.find(cited->row);
  if (row == rows.end()) {
    return absl::StrCat("cites docs/plan/followups/", cited->row,
                        ".tsv, which does not exist at the range's base");
  }
  if (!RowQuotesRuss(row->second, cited->date)) {
    return absl::StrCat(cited->row, " has no `russ, ", cited->date,
                        "` followed by a quoted sentence");
  }
  return "";
}

// The output of a git command that has to succeed.
absl::StatusOr<std::string> Capture(CommandRunner &runner,
                                    std::vector<std::string> argv) {
  std::string line = absl::StrJoin(argv, " ");
  ASSIGN_OR_RETURN(CommandResult result, runner.Run(argv));
  if (result.exit_code != 0) {
    return InternalErrorBuilder() << "`" << line << "` exit "
                                  << result.exit_code << ": " << result.output;
  }
  return std::move(result.output);
}

// A file a commit changes: its status letter, its path before and after.
struct Change {
  std::string status;
  std::string old_path;
  std::string new_path;
};

// The files of `git diff-tree --name-status -z`: `STATUS NUL PATH NUL`, and
// for a rename `R100 NUL OLD NUL NEW NUL`.
std::vector<Change> ParseChanges(std::string_view output) {
  std::vector<std::string_view> tokens = absl::StrSplit(output, '\0');
  std::vector<Change> changes;
  std::size_t at = 0;
  while (at + 1 < tokens.size()) {
    std::size_t used =
        tokens[at].starts_with('R') ? kRenameTokens : kPlainTokens;
    if (at + used > tokens.size()) break;
    changes.push_back({.status = std::string(tokens[at]),
                       .old_path = std::string(tokens[at + 1]),
                       .new_path = std::string(tokens[at + used - 1])});
    at += used;
  }
  return changes;
}

// What a finding of each kind (in the order of GrowsFindingKind) says before
// the list's path.
constexpr std::array<std::string_view, 9> kFindingLabels = {
    "list grew",
    "list no longer shrink-only",
    "unreadable marker",
    "row not of the list's format",
    "header says the list only shrinks, no # shrink-only: line",
    "Grows: trailer cannot waive",
    "Grows: trailer for a list that did not grow",
    "list's marker changed",
    "marker in a file that is not .txt"};

// The fix a finding of each kind is told, after the list's entry. A list
// that grew has none here: kGrowsFix says what to do with it.
constexpr std::array<std::string_view, 9> kFindingFixes = {
    "",
    "put the list back with its `# shrink-only:` line, or add a `Grows:` "
    "line for it as for growth; see docs/rules/process/test-weakening.md",
    "write the marker as one line, `# shrink-only: FORMAT [approval=russ] "
    "[prefix=P]`, FORMAT one of lines, word, count, bar-count or bars:N",
    "make the row of the list's FORMAT, the word on its marker line, or take "
    "the row out",
    "add the marker line for the list's FORMAT, or take out of its header "
    "the words that say it only shrinks",
    "name the list's PATH and a reason, `Grows: PATH REASON`, on one line the "
    "presubmit reads whole (`is over N columns` gives its limit); a russ list "
    "cites "
    "`russ YYYY-MM-DD Fnnnn`",
    "take the `Grows:` line out of the message: the list did not grow",
    "write the marker back as it was, or waive the change with a `Grows:` "
    "line as for growth",
    "name the file .txt: grows_tool reads the marker of .txt files only, so "
    "in this file a raised count would pass",
};

// The report's lines of a finding.
std::string FormatFinding(const GrowsFinding &finding) {
  std::string text = absl::StrCat(
      "  ", kFindingLabels[static_cast<std::size_t>(finding.kind)], ": ",
      finding.list, finding.entry.empty() ? "" : ": ", finding.entry);
  if (finding.kind == GrowsFindingKind::kGrew) {
    absl::StrAppend(&text, " (before ", finding.before, ", after ",
                    finding.after, ")");
  }
  std::string_view fix = kFindingFixes[static_cast<std::size_t>(finding.kind)];
  if (!fix.empty()) absl::StrAppend(&text, "; fix: ", fix);
  text.push_back('\n');
  for (std::string_view line :
       absl::StrSplit(finding.old_text, '\n', absl::SkipEmpty())) {
    absl::StrAppend(&text, "    - ", line, "\n");
  }
  for (std::string_view line :
       absl::StrSplit(finding.new_text, '\n', absl::SkipEmpty())) {
    absl::StrAppend(&text, "    + ", line, "\n");
  }
  return text;
}

}  // namespace

namespace {

// The format of the marker's first word, false when it is none.
bool ReadFormat(std::string_view word, ShrinkMarker &marker) {
  if (word == "no") {
    marker.format = ListFormat::kNotRatchet;
  } else if (word == "lines") {
    marker.format = ListFormat::kLines;
  } else if (word == "word") {
    marker.format = ListFormat::kWord;
  } else if (word == "count") {
    marker.format = ListFormat::kCount;
  } else if (word == "bar-count") {
    marker.format = ListFormat::kBarCount;
  } else if (absl::ConsumePrefix(&word, "bars:") &&
             absl::SimpleAtoi(word, &marker.key_fields) &&
             marker.key_fields >= 1 && marker.key_fields <= kMostKeyFields) {
    marker.format = ListFormat::kBars;
  } else {
    return false;
  }
  return true;
}

// The marker of the words after the marker line's prefix.
absl::StatusOr<ShrinkMarker> ReadMarker(const std::vector<std::string> &words) {
  if (words.empty()) {
    return InvalidArgumentErrorBuilder() << "the marker names no format";
  }
  ShrinkMarker marker;
  marker.text = absl::StrJoin(words, " ");
  if (!ReadFormat(words.front(), marker)) {
    return InvalidArgumentErrorBuilder()
           << "unknown format `" << words.front() << "`";
  }
  for (std::size_t at = 1; at < words.size(); ++at) {
    std::string_view option = words[at];
    if (option == "approval=russ") {
      marker.needs_russ = true;
    } else if (absl::ConsumePrefix(&option, "prefix=") && !option.empty()) {
      marker.prefix = std::string(option);
    } else {
      return InvalidArgumentErrorBuilder()
             << "unknown option `" << words[at] << "`";
    }
  }
  return marker;
}

}  // namespace

absl::StatusOr<std::optional<ShrinkMarker>> ParseShrinkMarker(
    std::string_view contents) {
  std::optional<ShrinkMarker> found;
  for (std::string_view line : absl::StrSplit(contents, '\n')) {
    if (!absl::ConsumePrefix(&line, kShrinkOnlyMarker)) continue;
    if (found.has_value()) {
      return InvalidArgumentErrorBuilder()
             << "two " << kShrinkOnlyMarker << " lines";
    }
    ASSIGN_OR_RETURN(ShrinkMarker marker, ReadMarker(Words(line)));
    found = std::move(marker);
  }
  return found;
}

bool HeaderSaysShrinkOnly(std::string_view contents) {
  std::vector<std::string> header;
  for (std::string_view line : absl::StrSplit(contents, '\n')) {
    if (!absl::ConsumePrefix(&line, "#")) break;
    header.push_back(absl::AsciiStrToLower(line));
  }
  // Words, so that a break between two of them reads as a space.
  std::string text = absl::StrJoin(Words(absl::StrJoin(header, " ")), " ");
  return absl::StrContains(text, "shrinks") ||
         absl::StrContains(text, "only shrink") ||
         absl::StrContains(text, "does not grow") ||
         absl::StrContains(text, "never grows");
}

namespace {

bool IsRatchet(const std::optional<ShrinkMarker> &marker) {
  return marker.has_value() && marker->format != ListFormat::kNotRatchet;
}

// Whether the marker is a ratchet's and asks for russ's approval.
bool AsksForRuss(const std::optional<ShrinkMarker> &marker) {
  return marker.has_value() && marker->format != ListFormat::kNotRatchet &&
         marker->needs_russ;
}

// The marker `contents` had, none when it has none or cannot be read.
std::optional<ShrinkMarker> LenientMarker(std::string_view contents) {
  absl::StatusOr<std::optional<ShrinkMarker>> read =
      ParseShrinkMarker(contents);
  return read.ok() ? *std::move(read) : std::nullopt;
}

// What a file with no ratchet marker now is: a ratchet that lost its marker
// (growth), a list whose header says it shrinks (refused), or neither.
void AddLostMarker(std::string_view path, std::string_view after,
                   const std::optional<ShrinkMarker> &was,
                   const std::optional<ShrinkMarker> &marker,
                   ListVerdict &verdict) {
  if (IsRatchet(was)) {
    verdict.ratchet = true;
    verdict.growth.push_back(Finding(GrowsFindingKind::kMarkerRemoved, path,
                                     "the commit takes the marker away"));
  } else if (!marker.has_value() && HeaderSaysShrinkOnly(after)) {
    verdict.refused.push_back(Finding(GrowsFindingKind::kUnmarked, path, ""));
  }
}

// Whether `now` loosens `was` or only tightens it: a ratchet may ask for his
// approval it did not ask for, and no other change of the marker is safe.
bool SameMarker(const ShrinkMarker &was, const ShrinkMarker &now) {
  return was.format == now.format && was.key_fields == now.key_fields &&
         was.prefix == now.prefix && (now.needs_russ || !was.needs_russ);
}

// The growth of the rows `after` over the rows `before`, per group.
std::vector<GrowsFinding> RowGrowth(std::string_view path,
                                    const ParsedRows &after,
                                    const ParsedRows &before,
                                    const Renames &renames) {
  std::vector<GrowsFinding> growth;
  absl::btree_map<std::string, Group> was = Grouped(before.rows, renames);
  for (const auto &[key, group] : Grouped(after.rows, renames)) {
    auto old = was.find(key);
    std::int64_t old_weight = old == was.end() ? 0 : old->second.weight;
    if (group.weight <= old_weight) continue;
    GrowsFinding finding = Finding(GrowsFindingKind::kGrew, path, group.name);
    finding.before = old_weight;
    finding.after = group.weight;
    if (old != was.end()) {
      finding.old_text = absl::StrJoin(old->second.texts, "\n");
    }
    finding.new_text = absl::StrJoin(group.texts, "\n");
    growth.push_back(std::move(finding));
  }
  return growth;
}

}  // namespace

// The rule per format is in docs/rules/process/test-weakening.md ("Lists
// that only shrink"). Growth is a group's weight after the commit above its
// weight before, with the paths the commit renames mapped to their new
// names; a comment, a blank line and the order of rows are no change.
ListVerdict JudgeList(std::string_view path, std::string_view before,
                      std::string_view after, const Renames &renames) {
  ListVerdict verdict;
  std::optional<ShrinkMarker> was = LenientMarker(before);
  absl::StatusOr<std::optional<ShrinkMarker>> read = ParseShrinkMarker(after);
  if (!read.ok()) {
    verdict.ratchet = true;
    verdict.refused.push_back(
        Finding(GrowsFindingKind::kBadMarker, path, read.status().ToString()));
    return verdict;
  }
  const std::optional<ShrinkMarker> &marker = *read;
  // A trailer is judged by the marker the list had: dropping `approval=russ`
  // needs his word, as growing the list did.
  verdict.needs_russ = IsRatchet(was) ? AsksForRuss(was) : AsksForRuss(marker);
  if (!marker.has_value() || marker->format == ListFormat::kNotRatchet) {
    AddLostMarker(path, after, was, marker, verdict);
    return verdict;
  }
  verdict.ratchet = true;
  ParsedRows now = ParseRows(after, *marker);
  for (const std::string &bad : now.bad) {
    verdict.refused.push_back(Finding(GrowsFindingKind::kBadRow, path, bad));
  }
  // The rows before are read as the list read them then; a list whose marker
  // changed is one finding, for a trailer to waive, and its rows are not
  // compared across two formats.
  const ShrinkMarker *old = nullptr;
  if (was.has_value() && was->format != ListFormat::kNotRatchet) old = &*was;
  if (old != nullptr && !SameMarker(*old, *marker)) {
    verdict.growth.push_back(Finding(
        GrowsFindingKind::kMarkerChanged, path,
        absl::StrCat("from `", old->text, "` to `", marker->text, "`")));
    return verdict;
  }
  for (GrowsFinding &finding :
       RowGrowth(path, now, ParseRows(before, old == nullptr ? *marker : *old),
                 renames)) {
    verdict.growth.push_back(std::move(finding));
  }
  return verdict;
}

ListVerdict JudgeRemovedList(std::string_view path, std::string_view before) {
  ListVerdict verdict;
  absl::StatusOr<std::optional<ShrinkMarker>> read = ParseShrinkMarker(before);
  if (!read.ok() || !IsRatchet(*read)) return verdict;
  verdict.ratchet = true;
  verdict.needs_russ = AsksForRuss(*read);
  verdict.growth.push_back(
      Finding(GrowsFindingKind::kMarkerRemoved, path,
              "the commit deletes the list or moves it out of .txt"));
  return verdict;
}

std::optional<RussCitation> ParseRussCitation(std::string_view reason) {
  std::vector<std::string_view> words = absl::StrSplit(reason, ' ');
  constexpr std::size_t kWords = 3;
  if (words.size() != kWords || words[0] != "russ") return std::nullopt;
  std::string_view date = words[1];
  std::string_view row = words[2];
  if (date.size() != kDateLength) return std::nullopt;
  for (std::size_t at = 0; at < kDateLength; ++at) {
    bool dash = at == kFirstDash || at == kSecondDash;
    if (dash ? date[at] != '-'
             : !absl::ascii_isdigit(static_cast<unsigned char>(date[at]))) {
      return std::nullopt;
    }
  }
  if (!absl::ConsumePrefix(&row, "F") || row.empty() ||
      !absl::c_all_of(row, [](char c) {
        return absl::ascii_isdigit(static_cast<unsigned char>(c));
      })) {
    return std::nullopt;
  }
  return RussCitation{.date = std::string(date), .row = absl::StrCat("F", row)};
}

bool RowQuotesRuss(std::string_view row, std::string_view date) {
  std::string needle = absl::StrCat("russ, ", date);
  std::size_t at = row.find(needle);
  if (at == std::string_view::npos) return false;
  row.remove_prefix(at + needle.size());
  // His words follow the date at once, in one field of the row.
  if (!absl::ConsumePrefix(&row, ": \"") && !absl::ConsumePrefix(&row, " \"")) {
    return false;
  }
  std::size_t close = row.find('"');
  if (close == std::string_view::npos) return false;
  std::string_view words = row.substr(0, close);
  return !absl::StripAsciiWhitespace(words).empty() &&
         words.find_first_of("\t\n") == std::string_view::npos;
}

std::vector<GrowsWaiver> GrowsWaivers(std::string_view message) {
  message = absl::StripTrailingAsciiWhitespace(message);
  std::vector<std::string_view> lines = absl::StrSplit(message, '\n');
  // The last paragraph: the lines after the last blank one.
  std::size_t first = lines.size();
  while (first > 0 && !absl::StripAsciiWhitespace(lines[first - 1]).empty()) {
    --first;
  }
  std::vector<GrowsWaiver> waivers;
  for (std::size_t at = first; at < lines.size(); ++at) {
    std::string_view line = lines[at];
    bool too_long = line.size() > kGrowsLineColumns;
    if (!absl::ConsumePrefix(&line, "Grows:")) continue;
    line = absl::StripAsciiWhitespace(line);
    std::size_t space = line.find_first_of(" \t");
    GrowsWaiver waiver = {.path = std::string(line.substr(0, space)),
                          .too_long = too_long};
    if (space != std::string_view::npos) {
      waiver.reason =
          std::string(absl::StripAsciiWhitespace(line.substr(space)));
    }
    waivers.push_back(std::move(waiver));
  }
  return waivers;
}

namespace {

// What the trailers do for a list that grew: its line when one waives, else
// the findings (the growth, and why a trailer for it could not waive).
void JudgeGrown(const std::string &path, const ListVerdict &verdict,
                const std::vector<GrowsWaiver> &waivers, const CitedRows &rows,
                GrowsCommit &commit) {
  std::string problem;
  for (const GrowsWaiver &waiver : waivers) {
    if (waiver.path != path) continue;
    std::string found = WaiverProblem(waiver, verdict.needs_russ, rows);
    if (found.empty()) {
      commit.waived.push_back(absl::StrCat(path, ": ", waiver.reason));
      return;
    }
    if (problem.empty()) problem = std::move(found);
  }
  if (!problem.empty()) {
    commit.findings.push_back(
        Finding(GrowsFindingKind::kBadWaiver, path, std::move(problem)));
  }
  for (const GrowsFinding &finding : verdict.growth) {
    commit.findings.push_back(finding);
  }
}

}  // namespace

GrowsCommit JudgeCommit(std::string_view id,
                        const absl::btree_map<std::string, ListVerdict> &lists,
                        std::string_view message, const CitedRows &rows) {
  GrowsCommit commit = {.id = std::string(id)};
  std::vector<GrowsWaiver> waivers = GrowsWaivers(message);
  // Every `Grows:` line of the last paragraph is a waiver, so one more in
  // the message is above it.
  commit.misplaced_waiver =
      absl::c_count_if(absl::StrSplit(message, '\n'),
                       [](std::string_view line) {
                         return absl::StartsWith(line, "Grows:");
                       }) > static_cast<std::ptrdiff_t>(waivers.size());
  for (const auto &[path, verdict] : lists) {
    for (const GrowsFinding &finding : verdict.refused) {
      commit.findings.push_back(finding);
    }
    if (!verdict.growth.empty()) {
      JudgeGrown(path, verdict, waivers, rows, commit);
    }
  }
  for (const GrowsWaiver &waiver : waivers) {
    if (waiver.path.empty()) {
      commit.findings.push_back(
          Finding(GrowsFindingKind::kBadWaiver, "(no path)", "names no list"));
      continue;
    }
    auto found = lists.find(waiver.path);
    if (found == lists.end() || found->second.growth.empty()) {
      commit.findings.push_back(Finding(GrowsFindingKind::kStaleWaiver,
                                        waiver.path,
                                        "the commit does not grow it"));
    }
  }
  return commit;
}

bool GrowsReport::Accepted() const {
  return absl::c_all_of(commits, [](const GrowsCommit &commit) {
    return commit.findings.empty();
  });
}

namespace {

using ListVerdicts = absl::btree_map<std::string, ListVerdict>;

// The verdict on the list `change` is, if it is one: a file deleted or moved
// out of .txt is judged by its old contents, any other .txt by both.
absl::Status JudgeChange(CommandRunner &runner, const std::string &id,
                         const Change &change, const Renames &renames,
                         ListVerdicts &lists) {
  bool old_txt = change.old_path.ends_with(".txt");
  bool gone =
      change.status == "D" || (change.status.starts_with('R') && old_txt &&
                               !change.new_path.ends_with(".txt"));
  if (gone && !old_txt) return absl::OkStatus();
  if (gone) {
    ASSIGN_OR_RETURN(
        std::string before,
        Capture(runner,
                {"git", "show", absl::StrCat(id, "^:", change.old_path)}));
    ListVerdict verdict = JudgeRemovedList(change.old_path, before);
    if (verdict.ratchet) lists[change.old_path] = std::move(verdict);
    return absl::OkStatus();
  }
  if (!change.new_path.ends_with(".txt")) return absl::OkStatus();
  ASSIGN_OR_RETURN(
      std::string after,
      Capture(runner, {"git", "show", absl::StrCat(id, ":", change.new_path)}));
  std::string before;
  if (change.status != "A") {
    ASSIGN_OR_RETURN(
        before, Capture(runner, {"git", "show",
                                 absl::StrCat(id, "^:", change.old_path)}));
  }
  ListVerdict verdict = JudgeList(change.new_path, before, after, renames);
  if (verdict.ratchet || !verdict.refused.empty()) {
    lists[change.new_path] = std::move(verdict);
  }
  return absl::OkStatus();
}

// Whether `path` is a C or C++, Python, Starlark, shell or Markdown file, or
// a BUILD file: the sources, tests and docs that quote the marker in
// examples and fixtures, which are not lists.
bool QuotesMarker(std::string_view path) {
  constexpr std::array<std::string_view, 10> kSuffixes = {
      ".cc", ".h", ".c", ".cpp", ".hpp", ".py", ".bzl", ".bazel", ".md", ".sh"};
  return absl::c_any_of(kSuffixes, [&](std::string_view suffix) {
    return path.ends_with(suffix);
  });
}

// The files the commit adds or changes that may be a list with a marker the
// check would ignore: not .txt (a list moved out of .txt is already a
// finding), and no source or doc file.
std::vector<std::string> ListLikeFiles(const std::vector<Change> &changes) {
  std::vector<std::string> paths;
  for (const Change &change : changes) {
    bool moved_out =
        change.status.starts_with('R') && change.old_path.ends_with(".txt");
    if (change.status != "D" && !moved_out &&
        !change.new_path.ends_with(".txt") && !QuotesMarker(change.new_path)) {
      paths.push_back(change.new_path);
    }
  }
  return paths;
}

// The files of `paths` at `id` that have a marker line, as grows.cc reads
// one (at the start of a line); one `git grep` for all of them.
absl::Status JudgeSuffixes(CommandRunner &runner, const std::string &id,
                           const std::vector<std::string> &paths,
                           ListVerdicts &lists) {
  if (paths.empty()) return absl::OkStatus();
  std::vector<std::string> argv = {
      "git", "grep", "-l", "-z", "-e", absl::StrCat("^", kShrinkOnlyMarker),
      id,    "--"};
  argv.insert(argv.end(), paths.begin(), paths.end());
  ASSIGN_OR_RETURN(CommandResult found, runner.Run(argv));
  // git-grep(1): 1 is no match.
  constexpr int kNoMatch = 1;
  if (found.exit_code != 0 && found.exit_code != kNoMatch) {
    return InternalErrorBuilder()
           << "`" << absl::StrJoin(argv, " ") << "` exit " << found.exit_code
           << ": " << found.output;
  }
  for (std::string_view hit :
       absl::StrSplit(found.output, '\0', absl::SkipEmpty())) {
    absl::ConsumePrefix(&hit, absl::StrCat(id, ":"));
    ListVerdict verdict;
    verdict.refused.push_back(
        Finding(GrowsFindingKind::kMarkerNotInTxt, hit, ""));
    lists[std::string(hit)] = std::move(verdict);
  }
  return absl::OkStatus();
}

// The verdicts on the lists (the .txt files) the commit changes.
absl::StatusOr<ListVerdicts> CommitLists(CommandRunner &runner,
                                         const std::string &id) {
  ASSIGN_OR_RETURN(
      std::string names,
      Capture(runner, {"git", "diff-tree", "-r", "-M", "--no-commit-id",
                       "--name-status", "-z", "--root", id}));
  std::vector<Change> changes = ParseChanges(names);
  Renames renames;
  for (const Change &change : changes) {
    if (change.status.starts_with('R')) {
      renames[change.old_path] = change.new_path;
    }
  }
  ListVerdicts lists;
  for (const Change &change : changes) {
    RETURN_IF_ERROR(JudgeChange(runner, id, change, renames, lists));
  }
  RETURN_IF_ERROR(JudgeSuffixes(runner, id, ListLikeFiles(changes), lists));
  return lists;
}

// The base of the range, the parent of its first commit: none when the first
// commit is a root. `git rev-parse --verify --quiet` exits 1 for that and says
// nothing; any other failure is an error.
absl::StatusOr<std::optional<std::string>> BaseOf(CommandRunner &runner,
                                                  const std::string &first) {
  std::vector<std::string> argv = {"git", "rev-parse", "--verify", "--quiet",
                                   absl::StrCat(first, "^")};
  ASSIGN_OR_RETURN(CommandResult result, runner.Run(argv));
  constexpr int kNotFound = 1;
  if (result.exit_code == kNotFound) return std::nullopt;
  if (result.exit_code != 0) {
    return InternalErrorBuilder()
           << "`" << absl::StrJoin(argv, " ") << "` exit " << result.exit_code
           << ": " << result.output;
  }
  return std::string(absl::StripAsciiWhitespace(result.output));
}

// The followups rows the commit's trailers cite, as they are at the range's
// base: the approval must already be on main, not arrive in the change it
// waives. A row the base lacks has no entry.
absl::StatusOr<CitedRows> CitedRowsOf(CommandRunner &runner,
                                      const std::string &first,
                                      std::string_view message) {
  CitedRows rows;
  std::optional<std::string> base;
  bool base_read = false;
  for (const GrowsWaiver &waiver : GrowsWaivers(message)) {
    std::optional<RussCitation> cited = ParseRussCitation(waiver.reason);
    if (!cited.has_value() || rows.contains(cited->row)) continue;
    if (!base_read) {
      ASSIGN_OR_RETURN(base, BaseOf(runner, first));
      base_read = true;
    }
    if (!base.has_value()) continue;
    std::string path = absl::StrCat("docs/plan/followups/", cited->row, ".tsv");
    ASSIGN_OR_RETURN(
        std::string listed,
        Capture(runner, {"git", "ls-tree", "--name-only", *base, "--", path}));
    if (listed.empty()) continue;
    ASSIGN_OR_RETURN(
        rows[cited->row],
        Capture(runner, {"git", "show", absl::StrCat(*base, ":", path)}));
  }
  return rows;
}

}  // namespace

absl::StatusOr<GrowsReport> CheckGrows(CommandRunner &runner,
                                       const GrowsOptions &options) {
  if (options.first.empty() || options.last.empty()) {
    return InvalidArgumentErrorBuilder()
           << "the range's commits must be named (GrowsOptions::first and "
              "GrowsOptions::last)";
  }
  GrowsReport report;
  ASSIGN_OR_RETURN(std::string first,
                   Capture(runner, {"git", "rev-parse", "--verify",
                                    absl::StrCat(options.first, "^{commit}")}));
  ASSIGN_OR_RETURN(std::string last,
                   Capture(runner, {"git", "rev-parse", "--verify",
                                    absl::StrCat(options.last, "^{commit}")}));
  report.first = std::string(absl::StripTrailingAsciiWhitespace(first));
  report.last = std::string(absl::StripTrailingAsciiWhitespace(last));
  ASSIGN_OR_RETURN(
      std::string listed,
      Capture(runner, {"git", "rev-list", "--reverse",
                       absl::StrCat(report.first, "..", report.last)}));
  std::vector<std::string> ids = {report.first};
  for (std::string_view id : absl::StrSplit(listed, '\n', absl::SkipEmpty())) {
    ids.emplace_back(id);
  }
  for (const std::string &id : ids) {
    ASSIGN_OR_RETURN(ListVerdicts lists, CommitLists(runner, id));
    ASSIGN_OR_RETURN(std::string message,
                     Capture(runner, {"git", "log", "-1", "--format=%B", id}));
    ASSIGN_OR_RETURN(CitedRows rows,
                     CitedRowsOf(runner, report.first, message));
    GrowsCommit commit = JudgeCommit(id, lists, message, rows);
    if (!commit.findings.empty() || !commit.waived.empty()) {
      report.commits.push_back(std::move(commit));
    }
  }
  return report;
}

namespace {

// What a refused range is told: the refusal is the one place its author is
// sure to read (russ, 2026-12-17).
constexpr std::string_view kGrowsFix =
    "fix: a list whose header has `# shrink-only:` takes no new entry: fix "
    "what the new entry admits and take it out. If the entry has to stay, "
    "add a line `Grows: PATH REASON` (the list's path, then why) to the last "
    "paragraph of the message of the commit that adds it, beside its other "
    "trailers, and send it to the reviewer to judge; a list marked "
    "`approval=russ` takes only `Grows: PATH russ YYYY-MM-DD Fnnnn`, the day "
    "he approved and the followups row that "
    "records it, so ask him first. A marker is not edited to make room, and "
    "a `Grows:` line for a list that did not grow is taken out. See "
    "docs/rules/process/test-weakening.md, \"Lists that only shrink\".\n";

}  // namespace

std::string FormatGrowsReport(const GrowsReport &report) {
  auto short_id = [](std::string_view id) {
    return std::string(id.substr(0, kShortIdLength));
  };
  std::string text = absl::StrCat(
      "grows: ", report.Accepted() ? "ACCEPTED" : "REJECTED",
      "\nrange: ", short_id(report.first), "..", short_id(report.last), "\n");
  if (report.commits.empty()) {
    absl::StrAppend(&text, "no findings\n");
    return text;
  }
  for (const GrowsCommit &commit : report.commits) {
    absl::StrAppend(&text, "commit ", short_id(commit.id), ":\n");
    for (const GrowsFinding &finding : commit.findings) {
      absl::StrAppend(&text, FormatFinding(finding));
    }
    for (const std::string &waived : commit.waived) {
      absl::StrAppend(&text, "  waived by Grows: ", waived, "\n");
    }
    if (commit.misplaced_waiver && !commit.findings.empty()) {
      absl::StrAppend(&text,
                      "  its message has a `Grows:` line that is not read: "
                      "only the last paragraph is; move it beside the other "
                      "trailers\n");
    }
  }
  if (!report.Accepted()) absl::StrAppend(&text, kGrowsFix);
  return text;
}

}  // namespace dcfs
