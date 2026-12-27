// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The friends that a class of the product's code may not have.
//
// The matcher tools/style_matchers/friend_of_testonly.query judges the friend
// classes. It cannot see a friend that is a whole class template
// (`template <class T> friend class R;`), nor ask in which file a friend
// function was first declared. Those are judged here, by name.
#ifndef DCFS_TOOLS_REPO_SHAPE_TESTONLY_FRIENDS_H_
#define DCFS_TOOLS_REPO_SHAPE_TESTONLY_FRIENDS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// No class of the product's code has a friend that is a class template or a
// free function of a file of tests. A name that other code defines too is not
// refused. A forward declaration does not define it: a qualified friend only
// compiles after one.
std::vector<Refusal> NoTestonlyFriends(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_TESTONLY_FRIENDS_H_
