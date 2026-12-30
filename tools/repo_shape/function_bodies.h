// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The functions that a C++ source defines, found in its text.
#ifndef DCFS_TOOLS_REPO_SHAPE_FUNCTION_BODIES_H_
#define DCFS_TOOLS_REPO_SHAPE_FUNCTION_BODIES_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

struct FunctionBody {
  size_t begin = 0;  // its `{`
  size_t end = 0;    // its `}`
  // The name before the parameters, with the classes around the body:
  // `Foo::Bar`.
  std::string name;
};

// The bodies in `code` (CodeText's), in their order. What is inside one, a
// lambda or a class, is a part of it. A constructor that initializes a member
// with braces has a body for each such brace and one for its own.
std::vector<FunctionBody> FunctionBodies(std::string_view code);

// The name of the function of `bodies` that `offset` is in, or empty.
std::string FunctionAround(const std::vector<FunctionBody> &bodies,
                           size_t offset);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_FUNCTION_BODIES_H_
