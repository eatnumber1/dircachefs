// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_REPO_SHAPE_CLEAN_TREE_TESTONLY_H_
#define DCFS_TOOLS_REPO_SHAPE_CLEAN_TREE_TESTONLY_H_

#include <string>

#include "absl/container/btree_map.h"

namespace dcfs {

// The files of a tree in which no check finds a problem: the lists that the
// checks compare a tree with, all of them empty, by their paths.
absl::btree_map<std::string, std::string> CleanTree();

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_CLEAN_TREE_TESTONLY_H_
