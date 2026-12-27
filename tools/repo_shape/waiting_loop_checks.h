// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The check of the loops that wait by the clock or try again and again.
#ifndef DCFS_TOOLS_REPO_SHAPE_WAITING_LOOP_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_WAITING_LOOP_CHECKS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// A loop of our C, C++, shell and Python that sleeps or counts attempts says in
// a comment, inside it or directly above it, who approved it or why nothing
// better can be known; one that sleeps alone may say what cannot signal. The
// sleeps of a script that tools/repo_shape_sleeps.txt lists are that list's,
// and tools/repo_shape_waiting_loops.txt counts the loops that were there when
// the check began.
std::vector<Refusal> WaitingLoopsExcused(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_WAITING_LOOP_CHECKS_H_
