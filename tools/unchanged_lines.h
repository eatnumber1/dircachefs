// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The lines of a change that change no behaviour (docs/coverage.md, "Diff
// coverage"): the one computation that the history gate's choice of files and
// tests and the diff-coverage check's judgement of lines both read, through
// tools/unchanged_lines_main.cc.
#ifndef DCFS_TOOLS_UNCHANGED_LINES_H_
#define DCFS_TOOLS_UNCHANGED_LINES_H_

#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// The namespaces whose declaration (`namespace Q {` or `namespace dcfs::Q
// {`) the removed lines of `diff` (a `git diff -U0`) hold and the added lines
// do not: candidates of a namespace the range retires, which the caller
// confirms against the tree.
std::vector<std::string> RemovedNamespaces(std::string_view diff);

// The added lines of one file of a diff: how many there are, and the numbers
// (of the new side) of those that change no behaviour.
struct AddedLines {
  int added = 0;
  std::vector<int> unchanged;
};

// The added lines of each file of `diff` (a `git diff -U0` as the
// diff-coverage check reads it). A hunk is unchanged when the tokens of its
// added lines equal those of its removed lines once `Q::` (and then also
// `dcfs::Q::`) is deleted from the removed side for each Q of `retired`: a
// reflow of the same tokens. Otherwise, a hunk that adds as many lines as it
// removes has its added line i unchanged when it reads as its removed line i
// does; lines with no token are unchanged. White space and comments are no
// tokens, except in the files of `raw_strings` (which hold a raw string, in
// which `//` is no comment).
std::map<std::string, AddedLines> AddedLinesOf(
    std::string_view diff, const std::vector<std::string> &retired,
    const std::set<std::string> &raw_strings);

// The rows of the tool's output: `file ADDED NAME` for each file with a hunk
// and `unchanged LINE NAME` for each of its unchanged lines, and back.
std::string FormatUnchangedRows(const std::map<std::string, AddedLines> &files);
std::map<std::string, AddedLines> ParseUnchangedRows(std::string_view rows);

}  // namespace dcfs

#endif  // DCFS_TOOLS_UNCHANGED_LINES_H_
