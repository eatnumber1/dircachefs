// SPDX-License-Identifier: MIT
// The check of the russ-gated files (plan step 25.62): a range of commits may
// change a file that only russ may change (tools/gated_files.txt) only if a
// commit message of the range carries his approval for that file. The logic
// only; git is run by a CommandRunner, so the unit tests script it.
#ifndef DCFS_TOOLS_GATED_FILES_H_
#define DCFS_TOOLS_GATED_FILES_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "tools/test_first.h"

namespace dcfs::gated_files {

// The list of gated files, read at the range's last commit. The list is gated
// whatever it says, so a branch cannot widen its own exemption.
inline constexpr char kGatedList[] = "tools/gated_files.txt";

// A line of the list: `path | the rule that says only russ may change it`.
struct GatedFile {
  std::string path;
  std::string rule;
};

// The list's lines; `#` starts a comment line. An error Status names the line
// with no path or no rule, and a path listed twice.
absl::StatusOr<std::vector<GatedFile>> ParseGatedList(std::string_view text);

// russ's approval of a change to one file, as a commit message carries it:
//
//   Russ-approved: PATH (russ, YYYY-MM-DD: "HIS WORDS")
//
// at the start of a line. The tool cannot tell his words from invented ones:
// the orchestrator asks him and copies them in.
struct Approval {
  std::string path;
  std::string date;
  std::string quote;
};

struct Approvals {
  std::vector<Approval> found;
  // Lines that start with the keyword and are not of that form, whole: such a
  // line approves nothing and refuses the range, so a typo is not skipped.
  std::vector<std::string> malformed;
};

Approvals ReadApprovals(std::string_view message);

struct Options {
  std::string first;  // the range's first commit (any revision git resolves)
  std::string last;   // the range's last commit
};

// A gated file the range changes and the approval that covers it.
struct Touch {
  std::string path;
  std::string commit;       // the first commit of the range that changes it
  std::string approved_in;  // the commit with the approval; empty: none
  Approval approval;
};

struct Report {
  std::string first;  // full commit ids
  std::string last;
  std::vector<Touch> touched;
  std::vector<std::string> reasons;  // why the range is refused

  bool Accepted() const { return reasons.empty(); }
};

// Checks the commits from `first` to `last`, both included. An error Status
// means the check could not be made; a range that fails it is a Report that
// is refused.
absl::StatusOr<Report> CheckRange(test_first::CommandRunner &runner,
                                  const Options &options);

// The report as the text a merge record quotes.
std::string FormatReport(const Report &report);

}  // namespace dcfs::gated_files

#endif  // DCFS_TOOLS_GATED_FILES_H_
