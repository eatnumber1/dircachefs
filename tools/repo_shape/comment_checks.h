// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of what our comments say. Each returns what is wrong with the
// tree, and nothing if its rule holds.
#ifndef DCFS_TOOLS_REPO_SHAPE_COMMENT_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_COMMENT_CHECKS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// No comment names a step of a plan by its number, but for those that
// tools/repo_shape_step_numbers.txt counts.
std::vector<Refusal> StepNumbersInComments(const SourceTree &tree);

// No comment of more than ten lines stands directly above code, but for those
// that tools/repo_shape_comment_blocks.txt counts. One whose lines are mostly
// citations may have twenty. A licence line does not count.
std::vector<Refusal> LongCommentBlocks(const SourceTree &tree);

// A CamelCase name in a comment of our C and C++ is one that the code has, a
// file's name, a status code of Abseil or a name of another project, which
// tools/comment_names_outside.txt lists with its source.
std::vector<Refusal> CommentNames(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_COMMENT_CHECKS_H_
