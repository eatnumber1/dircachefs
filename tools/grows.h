// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The check of the lists that only shrink: about thirty files of the tree
// (tools/style_checks_allow.txt, the repo_shape_*.txt lists, ...) are
// ratchets, each checked against the tree by a test, and nothing stopped a
// commit from adding the row that admits a new violation. A commit that grows
// one carries a `Grows: PATH REASON` trailer
// (docs/rules/process/test-weakening.md, "Lists that only shrink").
// A ratchet's header declares it: `# shrink-only: FORMAT [prefix=TEXT]
// [approval=russ]`. The logic only; a CommandRunner runs git, so the unit
// tests script it.
#ifndef DCFS_TOOLS_GROWS_H_
#define DCFS_TOOLS_GROWS_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "weakens/command_runner.h"

namespace dcfs {

// The marker line of a ratchet's header.
inline constexpr char kShrinkOnlyMarker[] = "# shrink-only:";

// The shape of a ratchet's rows, which says what a row is and what growth is
// (grows.cc, ReadRow, has the rule of each).
enum class ListFormat {
  kNotRatchet,  // `no`: the header's words are about something else
  kLines,       // `lines`: the whole line is the entry
  kWord,        // `word`: the first word is the entry, the rest is a reason
  kCount,       // `count`: `PATH COUNT [| reason]`
  kBarCount,    // `bar-count`: `PATH|FUNCTION|CHECK|COUNT`
  kBars,        // `bars:N`: the first N `|`-separated fields are the entry
};

// What a ratchet's marker declares.
struct ShrinkMarker {
  ListFormat format = ListFormat::kNotRatchet;
  int key_fields = 1;       // for kBars
  std::string prefix;       // only rows that start with it are the ratchet
  bool needs_russ = false;  // `approval=russ`: a growth cites his words
  std::string text = {};    // the marker's words, for a report
};

// The marker of a file's contents: none when the file has no marker line; an
// error Status says what is wrong with a marker the file has (an unknown
// format or option, or two markers).
absl::StatusOr<std::optional<ShrinkMarker>> ParseShrinkMarker(
    std::string_view contents);

// Whether the leading comment block of `contents` says the list only
// shrinks or does not grow, whatever its line breaks.
bool HeaderSaysShrinkOnly(std::string_view contents);

enum class GrowsFindingKind {
  kGrew,            // a row or a count above what the list had
  kMarkerRemoved,   // the commit takes the ratchet's marker away
  kBadMarker,       // the marker cannot be read
  kBadRow,          // a row that is not of the list's format
  kUnmarked,        // the header says it only shrinks, and no marker
  kBadWaiver,       // a Grows: trailer that cannot waive
  kStaleWaiver,     // a Grows: trailer for a list that did not grow
  kMarkerChanged,   // the commit changes the ratchet's format or options
  kMarkerNotInTxt,  // a marker line in a file that is not .txt: ignored
};

// A problem a commit has with a list.
struct GrowsFinding {
  GrowsFindingKind kind;
  std::string list;           // the list's path
  std::string entry = {};     // kGrew: the entry; the others: what is wrong
  std::int64_t before = 0;    // kGrew: its weight before the commit
  std::int64_t after = 0;     // and after
  std::string old_text = {};  // kGrew: the rows of it before ...
  std::string new_text = {};  // ... and after
};

// The paths a commit renames, old to new: a row of the old path is the row of
// the new one.
using Renames = absl::btree_map<std::string, std::string>;

// What a commit does to one list file, from its contents before (empty when
// the commit adds it) and after.
struct ListVerdict {
  bool ratchet = false;     // the file is a ratchet (before or after)
  bool needs_russ = false;  // its marker asks for approval=russ
  // What a `Grows:` trailer naming the list waives.
  std::vector<GrowsFinding> growth = {};
  // What no trailer waives: a marker or row that cannot be read, and a
  // header that says it only shrinks with no marker.
  std::vector<GrowsFinding> refused = {};
};

ListVerdict JudgeList(std::string_view path, std::string_view before,
                      std::string_view after, const Renames &renames);

// One line of the commit message's last paragraph, `Grows: PATH REASON`.
struct GrowsWaiver {
  std::string path = {};
  std::string reason = {};
  bool too_long = false;  // the line is over kGrowsLineColumns
};

// The longest `Grows:` line a trailer block may have.
inline constexpr std::size_t kGrowsLineColumns = 72;

// The `Grows:` lines of the message's last paragraph.
std::vector<GrowsWaiver> GrowsWaivers(std::string_view message);

// What a list with approval=russ needs as its trailer's reason: `russ
// YYYY-MM-DD Fnnnn`, the date of his ruling and the followups row
// (docs/plan/followups/Fnnnn.tsv) that holds his words.
struct RussCitation {
  std::string date;
  std::string row;  // `Fnnnn`
};
std::optional<RussCitation> ParseRussCitation(std::string_view reason);

// Whether the text of a followups row has `russ, DATE` and, after it, a
// quoted sentence.
bool RowQuotesRuss(std::string_view row, std::string_view date);

// The followups rows a commit's trailers cite, by their `Fnnnn`: the row's
// text, or no entry when the commit has no such row.
using CitedRows = absl::btree_map<std::string, std::string>;

// What a commit that deletes a list file, or moves it out of `.txt`, does to
// it, from its contents before: the loss of its marker, when it had one.
ListVerdict JudgeRemovedList(std::string_view path, std::string_view before);

// One commit of the range with something to say: the findings no trailer
// waives, and the lists a trailer did waive (`PATH: REASON`).
struct GrowsCommit {
  std::string id;
  std::vector<GrowsFinding> findings = {};
  std::vector<std::string> waived = {};
  // The message has a `Grows:` line that is not read: it is outside the last
  // paragraph.
  bool misplaced_waiver = false;
};

// The commit's verdicts on the lists it changes, judged with its message's
// trailers: a growth a valid trailer names is waived, any other is a finding,
// and a trailer for a list that did not grow is a finding.
GrowsCommit JudgeCommit(std::string_view id,
                        const absl::btree_map<std::string, ListVerdict> &lists,
                        std::string_view message, const CitedRows &rows = {});

struct GrowsOptions {
  // The range's first commit (any revision git resolves); both are given.
  std::string first;
  std::string last;
};

struct GrowsReport {
  std::string first = {};  // full commit ids
  std::string last = {};
  std::vector<GrowsCommit> commits = {};  // those with findings or waivers

  bool Accepted() const;
};

// The exit code of a refused range: the contract the tool states (0
// accepted, 3 refused, 2 no verdict), as the weakens check's.
inline constexpr int kGrowsRefused = 3;

// Checks every commit of the range, from the first (included) to the last
// (included). An error Status means the check could not be made.
absl::StatusOr<GrowsReport> CheckGrows(CommandRunner &runner,
                                       const GrowsOptions &options);

// The report as the text a merge record quotes.
std::string FormatGrowsReport(const GrowsReport &report);

}  // namespace dcfs

#endif  // DCFS_TOOLS_GROWS_H_
