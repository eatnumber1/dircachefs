// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The calls of a C++ source that resolve a path from the current directory or
// from `/`.
#ifndef DCFS_TOOLS_REPO_SHAPE_PATH_CALLS_H_
#define DCFS_TOOLS_REPO_SHAPE_PATH_CALLS_H_

#include <compare>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// The functions of a header that take a path.
struct PathWrappers {
  absl::btree_set<std::string> path_only;
  // Those that take a DirFd, too, and resolve a relative path from it.
  absl::btree_set<std::string> at;
};

// Reads the wrappers in the text of `header` by the types and the names of
// their parameters.
PathWrappers PathWrappersOf(std::string_view header);

struct PathCall {
  int line = 0;          // from 1
  std::string function;  // that calls, or "(file scope)"
  std::string call;

  auto operator<=>(const PathCall &) const = default;
};

// The calls in `source` of a wrapper that takes only a path, or of an *at one
// that is given DirFd::Cwd() or an absolute path: a literal that begins with a
// `/`, or a path of /proc/self/fd. `syscalls` are in the namespace of that
// name. `backing` are plain functions, so a call of one counts in a header and
// in a source that includes theirs, which clang-tidy asks of each that calls.
//
// Not seen: a call through a pointer, and an absolute path in a variable that
// goes to an *at wrapper with another directory.
std::vector<PathCall> PathCallsOf(const SourceFile &source,
                                  const PathWrappers &syscalls,
                                  const PathWrappers &backing);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_PATH_CALLS_H_
