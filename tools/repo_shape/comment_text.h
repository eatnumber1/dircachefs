// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The comments and the prose of our files, in each language we write.
#ifndef DCFS_TOOLS_REPO_SHAPE_COMMENT_TEXT_H_
#define DCFS_TOOLS_REPO_SHAPE_COMMENT_TEXT_H_

#include <string>
#include <string_view>

#include "absl/container/btree_map.h"

namespace dcfs {

struct CommentLine {
  std::string text;    // with what opens the comment
  bool alone = false;  // nothing else is on the line
};

// The part that is a comment of each line that has one, by the line's number,
// from 1.
using CommentLines = absl::btree_map<int, CommentLine>;

// Whether ReadComments knows the language of `path`: C, C++, shell, Python and
// Starlark.
bool HasKnownComments(std::string_view path);

// The comments of `text`. A `#` in a here-document of shell is read as one, and
// a docstring is none.
CommentLines ReadComments(std::string_view path, std::string_view text);

// What a reader takes for prose, by the line's number: the lines of Markdown
// outside its fences, and the comments of code, with the docstrings of Python
// and the comments of TLA+.
absl::btree_map<int, std::string> ReadProse(std::string_view path,
                                            std::string_view text);

// `text` with every comment blanked.
std::string WithoutCommentsOf(std::string_view path, std::string_view text);

// `text` with every comment and what every string holds blanked, in C, C++,
// shell and Python, so that a word found in it is code. The quotes stay in
// shell and Python.
std::string CodeOf(std::string_view path, std::string_view text);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_COMMENT_TEXT_H_
