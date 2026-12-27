// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A comment or a page that names a file of this repository names one that is
// there: a file that is moved or deleted takes its mentions with it (class 1,
// "Dead references", of docs/plan/notes/cleaning-taxonomy-2026-11-18.md).
#ifndef TOOLS_CITED_FILES_H_
#define TOOLS_CITED_FILES_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "groundrules/refusal.h"

namespace dcfs {

// Not seen: a file named without its directory, a mention in a string or in a
// Python docstring, a path of another tree that looks like ours, and whether a
// symbol after the path exists.

struct TextFile {
  std::string path;
  std::string text;
};

// Whether the mentions of the file at `path` are judged: a page or a source of
// ours. Not docs/plan, which tells what was, third_party, data of tests, or
// the tests of tools, whose comments name the made-up files they write.
bool CitesAreJudged(std::string_view path);

// The mentions of files in `file`, in order: of a page all of it, of a source
// its comments. A mention is a path from the root of the tree that begins with
// one of its directories, and either ends in `.` and an extension or is two
// directories deep or more.
std::vector<std::string> CitedFiles(const TextFile &file);

// One refusal for each mention in `files` of a file that is not in `tracked`
// and has no line `PATH | REASON` in `allowlist` (the text of
// tools/cited_files_allow.txt), and for each line of it that is not of that
// form, or allows what no file mentions or what is there. A mention is good if
// a tracked path begins with it: so are a directory, a name without its
// extension (`dcfs/backing.{h,cc}`) and a pattern before its `*`.
std::vector<Refusal> CitedFilesProblems(
    const std::vector<TextFile> &files,
    const absl::btree_set<std::string> &tracked, std::string_view allowlist);

}  // namespace dcfs

#endif  // TOOLS_CITED_FILES_H_
