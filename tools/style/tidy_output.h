// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the style lint's actions (tools/style_checks.bzl) write, read into
// findings. The matchers of tools/style_matchers run in the same run of
// clang-tidy, as its custom checks: the matcher banned_std is the check
// `custom-banned-std`, and its findings carry the rule `banned_std`.
#ifndef DCFS_TOOLS_STYLE_TIDY_OUTPUT_H_
#define DCFS_TOOLS_STYLE_TIDY_OUTPUT_H_

#include <compare>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "absl/container/btree_set.h"

namespace dcfs {

// The rule of the diagnostics that list every function definition of ours
// (tools/style_matchers/00_functions.query).
inline constexpr std::string_view kFunctionRule = "function";
// Its reports are the calls TwinListProblems reads, not faults.
inline constexpr std::string_view kDoorCallRule = "door_twin_call";
inline constexpr std::string_view kUnorderedRule = "unordered_walk";
inline constexpr std::string_view kCheckInProductionRule =
    "check_in_production";
inline constexpr std::string_view kMacroUsageRule =
    "cppcoreguidelines-macro-usage";

// The paths of our C++, as a regular expression that begins with `^`.
inline constexpr std::string_view kOurPaths =
    "^(bedrock|dcfs|formal|fusewire|tools|bench|examples|test/qemu|"
    "third_party/(abseil_tips|debian|"
    "google_styleguide|linux|llvm|ltp|pynfs|sqlite_src|tcl|xfstests))/";

bool IsOurs(std::string_view path);

// `path` below the workspace: with no exec root before it and no `./`.
std::string WorkspacePath(std::string_view path);

struct StyleFinding {
  std::string file;
  int line = 0;
  int column = 0;
  std::string rule;
  // A check of clang-tidy's: its message. The function listing: the kind of
  // diagnostic, `:` and the source line. door_twin_call: the call's source
  // line. unordered_walk: the table walked. Any other matcher: empty.
  std::string message;

  // Neither is defaulted: docs/coverage.md, "A defaulted operator<=>".
  friend auto operator<=>(const StyleFinding &a, const StyleFinding &b) {
    return std::tie(a.file, a.line, a.column, a.rule, a.message) <=>
           std::tie(b.file, b.line, b.column, b.rule, b.message);
  }
  friend bool operator==(const StyleFinding &a, const StyleFinding &b) {
    return (a <=> b) == 0;
  }
};

struct TidyOutput {
  std::vector<StyleFinding> findings;
  std::vector<std::string> failures;  // what stopped clang-tidy, by line
};

TidyOutput ParseTidyOutput(std::string_view text);

// The table a walk names, from the two lines clang-tidy prints under the
// diagnostic (what follows their `|`): the caret of `carets` stands under the
// first character of the expression in `source`. `ctx.fills.inflight` for
// `for (auto &x : *ctx.fills.inflight) {`; `?` when the expression does not
// begin with a name.
std::string WalkedTable(std::string_view source, std::string_view carets);

// The header whose parse the output file `path` holds:
// `<package>/_style/<target>/<header>.parse.txt`.
std::string ParsedHeader(std::string_view path);

// The failure, or none, in `text`, the output of the parse of `header` alone
// by the compiler. It names the first error in a file of ours, for the ones
// after it follow from it.
std::vector<std::string> HeaderFailures(std::string_view text,
                                        std::string_view header);

// The macro that `finding` of cppcoreguidelines-macro-usage names; empty for
// any other finding.
std::string ReportedMacro(const StyleFinding &finding);

// The source files that have a clang-tidy output among `outputs`
// (`<package>/_style/<target>/<file>.tidy.txt`), and `*<target>` for each
// target that has one.
absl::btree_set<std::string> AnalysedFiles(
    std::span<const std::string> outputs);

}  // namespace dcfs

#endif  // DCFS_TOOLS_STYLE_TIDY_OUTPUT_H_
