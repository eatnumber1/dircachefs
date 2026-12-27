// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the shape checks read in the text of a Markdown file.
#ifndef DCFS_TOOLS_REPO_SHAPE_MARKDOWN_TEXT_H_
#define DCFS_TOOLS_REPO_SHAPE_MARKDOWN_TEXT_H_

#include <cstddef>
#include <string_view>
#include <vector>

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

// A link's target, as `[text](target)` has it.
struct MarkdownLink {
  std::string_view target;
  int line = 0;  // from 1
};

std::vector<MarkdownLink> MarkdownLinks(std::string_view text);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_MARKDOWN_TEXT_H_
