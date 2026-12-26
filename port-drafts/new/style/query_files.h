// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The matcher files, tools/style_matchers/<rule>.query: what clang-tidy is
// given of them, and what must hold of their text.
//
// The pinned clang-query takes `m` and `l` for `match` and `let`, leading
// blanks, a `#` as a comment anywhere outside a string, and a command that
// goes on over lines while its parentheses are open
// (//tools:style_matchers_test checks that).
#ifndef DCFS_TOOLS_STYLE_QUERY_FILES_H_
#define DCFS_TOOLS_STYLE_QUERY_FILES_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "tools/style/tidy_output.h"

namespace dcfs {

// The file that lists our functions and has the `let`s every matcher uses.
inline constexpr std::string_view kFunctionsFile = "00_functions";

// The matcher files' text, by name without `.query`.
using QueryFiles = absl::btree_map<std::string, std::string>;

// The configuration clang-tidy runs the matchers with: `tidy_config`
// (.clang-tidy) with `custom-*` enabled and a custom check for each of
// `queries`, its commands behind the `let`s of kFunctionsFile. The names of
// `libc_names` (tools/raw_syscalls_names.txt) are the `let failingLibc`.
//
// Each message is the name of its rule, for clang-tidy prints diagnostics of
// one place and one message as one. The comments of .clang-tidy are left out:
// the configuration is an input of every style action, so a comment that
// changed would lint the whole tree again.
absl::StatusOr<std::string> TidyConfig(std::string_view tidy_config,
                                       const QueryFiles &queries,
                                       std::string_view libc_names);

// What is wrong with `queries`: a file that is no known rule or does not name
// the section of docs/style.md it enforces, a rule with no file, and a path
// filter that skips a tree of ours. The one filter is `let ours` of
// kFunctionsFile, which every match says: with none, a matcher reports in
// every header of the toolchain (9 GB of output against 41 MB).
std::vector<std::string> QueryFileProblems(const QueryFiles &queries);

// A matcher that asks for a type reads it as written unless it says
// otherwise, so a `using` hides a type from it. Each such file has a known-bad
// fixture among `fixtures` (text by path) with an alias that a `// HIT` line
// uses, or says `# alias: WHY` an alias cannot matter to it.
std::vector<std::string> AliasFixtureProblems(
    const QueryFiles &queries,
    const absl::btree_map<std::string, std::string> &fixtures);

// The names that `twin_query` (thin_syscall_twin.query) lists against the thin
// functions that the Backing* functions call, which the findings of
// kDoorCallRule show.
std::vector<std::string> TwinListProblems(
    std::string_view twin_query, std::span<const StyleFinding> findings);

// The names that `raw_query` (raw_syscall.query) lists against `names`
// (tools/raw_syscalls_names.txt): one list in two files, because a query
// cannot read a file.
std::vector<std::string> RawNameProblems(std::string_view raw_query,
                                         std::string_view names);

}  // namespace dcfs

#endif  // DCFS_TOOLS_STYLE_QUERY_FILES_H_
