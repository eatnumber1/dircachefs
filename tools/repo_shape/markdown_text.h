// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the shape checks read in the text of a Markdown file.
#ifndef DCFS_TOOLS_REPO_SHAPE_MARKDOWN_TEXT_H_
#define DCFS_TOOLS_REPO_SHAPE_MARKDOWN_TEXT_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"

namespace dcfs {

struct MarkdownLine {
  std::string_view text;
  bool fenced = false;  // in a code fence, or the line that opens or closes one
};

std::vector<MarkdownLine> MarkdownLines(std::string_view text);

// A code span with its backticks, as offsets into the text it was found in.
struct CodeSpan {
  size_t begin = 0;
  size_t end = 0;
};

// The spans that a run of backticks opens and an equal run closes.
std::vector<CodeSpan> CodeSpans(std::string_view text);

// The code spans that a line break within a paragraph splits: it shows as a
// space.
int CountSplitCodeSpans(std::string_view text);

// The bullets whose marker is not `-`, and the opening code fences that name no
// language. A fence in a block quote is not seen.
int CountMarkdownFormProblems(std::string_view text);

// The lines that say I, we, our or us outside code and double quotes.
int CountFirstPersonLines(std::string_view text);

// The headings outside code fences, without their `#`s.
std::vector<std::string_view> MarkdownHeadings(std::string_view text);

// The anchors that a link can name: the one that GitHub makes of each heading,
// which gets `-1`, `-2` and so on where it is taken, and each `<a id="...">`
// outside code fences.
absl::btree_set<std::string> MarkdownAnchors(std::string_view text);

// A link's target, as `[text](target)` has it.
struct MarkdownLink {
  std::string_view target;
  int line = 0;  // from 1
};

std::vector<MarkdownLink> MarkdownLinks(std::string_view text);

// The path from the root of the tree that the link to `target` in the file
// `from` names, without its `#anchor`: a target that starts with `/` starts at
// the root, and the URL of a shared rule names it by its path in groundrules.
// nullopt for another URL and for an anchor of `from` itself.
std::optional<std::string> LinkedPath(std::string_view from,
                                      std::string_view target);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_MARKDOWN_TEXT_H_
