// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/test_ast.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "tools/mutation/cpp_operators.h"

namespace dcfs {

std::string NodeJson(std::string_view source, const TestNode &node) {
  std::vector<std::string> members = {
      absl::StrCat(R"("kind": ")", node.kind, R"(")")};
  if (!node.text.empty()) {
    size_t start = source.find(node.text);
    members.push_back(absl::StrCat(
        R"("range": {"begin": {"offset": )", start, R"(, "tokLen": )",
        CppTokens(node.text).front().size(), R"(}, "end": {"offset": )",
        start + node.text.size() - 1, R"(, "tokLen": 1}})"));
  }
  members.insert(members.end(), node.members.begin(), node.members.end());
  if (!node.inner.empty()) {
    members.push_back(
        absl::StrCat("\"inner\": [", absl::StrJoin(node.inner, ", "), "]"));
  }
  return absl::StrCat("{", absl::StrJoin(members, ", "), "}");
}

std::string TypeMember(std::string_view type) {
  return absl::StrCat(R"("type": {"qualType": ")", type, "\"}");
}

std::string ReferenceJson(std::string_view source, std::string_view name,
                          std::string_view kind) {
  return NodeJson(
      source, {.kind = "DeclRefExpr",
               .text = name,
               .members = {absl::StrCat(R"("referencedDecl": {"kind": ")", kind,
                                        R"(", "name": ")", name, "\"}")}});
}

std::string FunctionJson(std::string_view source,
                         const TestFunction &function) {
  std::string body =
      NodeJson(source, {.kind = "CompoundStmt", .inner = function.body});
  std::string node = NodeJson(
      source, {.kind = "FunctionDecl",
               .text = function.text,
               .inner = {body},
               .members = {R"("loc": {"file": "a.cc"})",
                           absl::StrCat(R"("name": ")", function.name, R"(")"),
                           TypeMember(function.type)}});
  node.pop_back();
  return absl::StrCat(node, "\n}\n");  // clang's last line of a document
}

}  // namespace dcfs
