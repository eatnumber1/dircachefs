// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The follow-up rows, docs/plan/followups/F<number>.tsv: each file is one line,
// id, date, owner, trigger, text and status, with tabs between them.
//
// A trigger is `merged:STEP`, `closed:ID` or `date:YYYY-MM-DD`, each with a
// note in parentheses after it if need be, or else free text.
#ifndef DCFS_TOOLS_REPO_SHAPE_FOLLOWUP_ROWS_H_
#define DCFS_TOOLS_REPO_SHAPE_FOLLOWUP_ROWS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

struct FollowupRow {
  std::string date;
  std::string owner;
  std::string trigger;
  std::string status;
};

// Whether a row with `status` is open: it is empty or starts with `open`.
bool IsOpenStatus(std::string_view status);

// What is wrong with a file, to follow its path: "has 5 fields, not 6".
struct FollowupDefect {
  std::string path;
  std::string what;
};

struct Followups {
  // The rows by their ids, also those with a defect of one field.
  absl::btree_map<std::string, FollowupRow> rows;
  std::vector<FollowupDefect> defects;
};

// Reads the rows of `tree`: each file of the directory but its README.md and
// BUILD.bazel.
Followups ReadFollowups(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_FOLLOWUP_ROWS_H_
