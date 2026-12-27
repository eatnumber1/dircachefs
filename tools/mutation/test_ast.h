// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The JSON of clang's AST dump, for what no real source makes clang print, or
// not surely.
#ifndef DCFS_TOOLS_MUTATION_TEST_AST_H_
#define DCFS_TOOLS_MUTATION_TEST_AST_H_

#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

struct TestNode {
  std::string_view kind;
  // The node's text, whose first place in the source is its range. Without one
  // the node has no range.
  std::string_view text = {};
  std::vector<std::string> inner = {};  // its children's JSON
  // More members of the object, like `"opcode": "<"`.
  std::vector<std::string> members = {};
};
std::string NodeJson(std::string_view source, const TestNode &node);

// The member that gives a node its type.
std::string TypeMember(std::string_view type);

// A reference to `name`, which is a declaration of the kind.
std::string ReferenceJson(std::string_view source, std::string_view name,
                          std::string_view kind = "FunctionDecl");

struct TestFunction {
  std::string_view name = "f";
  std::string_view type = "void ()";
  std::string_view text = {};          // as that of a node
  std::vector<std::string> body = {};  // the statements' JSON
};
// The document of a function in the file a.cc.
std::string FunctionJson(std::string_view source, const TestFunction &function);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_TEST_AST_H_
