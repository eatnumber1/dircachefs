// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of the form of our text. Each returns what is wrong with the tree,
// and nothing if its rule holds.
#ifndef DCFS_TOOLS_REPO_SHAPE_TEXT_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_TEXT_CHECKS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// No line of Markdown, Python, shell or Bazel is over 80 columns, but for those
// that tools/repo_shape_long_lines.txt counts, a table, a fence, a link's
// definition, and a line that one long word makes long. clang-format holds the
// C++ to it.
std::vector<Refusal> LongLines(const SourceTree &tree);

// No code span of Markdown runs over a line break, but for those that
// tools/repo_shape_split_spans.txt counts.
std::vector<Refusal> SplitCodeSpans(const SourceTree &tree);

// Markdown has `-` for its bullets and a language on each code fence, but for
// what tools/repo_shape_markdown_form.txt counts.
std::vector<Refusal> MarkdownForm(const SourceTree &tree);

// The files directly in docs/ do not say I, we, our or us, but for the lines
// that tools/repo_shape_first_person.txt counts.
std::vector<Refusal> FirstPersonInDocs(const SourceTree &tree);

// Our files are ASCII, but for the lines that tools/repo_shape_non_ascii.txt
// counts and what a tool printed.
std::vector<Refusal> AsciiOnly(const SourceTree &tree);

// tools/approved_binaries.txt has a row, `path | approver and date | reason`,
// for each file that git holds for binary, and for no other.
std::vector<Refusal> ApprovedBinaries(const SourceTree &tree);

// Each relative link of AGENTS.md names a file.
std::vector<Refusal> AgentsMdLinks(const SourceTree &tree);

// Each directory of third_party/ has a README.md.
std::vector<Refusal> ThirdPartyReadmes(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_TEXT_CHECKS_H_
