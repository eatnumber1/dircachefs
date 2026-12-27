// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/testonly_friends.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/flat_hash_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/style/cxx_text.h"

namespace dcfs {
namespace {

using Names = absl::flat_hash_set<std::string>;

// The names that files declare at namespace scope.
struct DeclaredNames {
  Names class_templates;
  Names functions;
};

enum class Declaration { kDefinition, kForward };

// Adds what `head` declares, the text of a statement up to its `;` or `{`. For
// a function that is a return type, a name and a parenthesis.
void AddDeclared(std::string_view head, DeclaredNames &names) {
  static const absl::NoDestructor<RE2> kTemplate(
      R"(template\s*<(?:[^<>]|<[^<>]*>)*>\s*)");
  static const absl::NoDestructor<RE2> kOther(
      R"(^(?:union|enum|using|typedef|friend|namespace|extern|#)|^[^(]*=)");
  static const absl::NoDestructor<RE2> kClass(
      R"((?:class|struct)\s+(?:\[\[[^\]]*\]\]\s*)?(?:\w+\s+)?(\w+)\b)");
  static const absl::NoDestructor<RE2> kFunction(
      R"([\w:<>,*&\s\[\]]+?[\s*&>](?:\w+::)*(\w+)\s*\()");
  static constexpr std::array<std::string_view, 11> kKeywords = {
      "if",      "for",      "while",         "switch",
      "return",  "sizeof",   "static_assert", "decltype",
      "alignof", "noexcept", "operator"};
  head = absl::StripAsciiWhitespace(head);
  bool templated = RE2::Consume(&head, *kTemplate);
  if (RE2::PartialMatch(head, *kOther)) return;
  std::string name;
  if (head.starts_with("class") || head.starts_with("struct")) {
    if (templated && RE2::Consume(&head, *kClass, &name)) {
      names.class_templates.insert(name);
    }
  } else if (RE2::Consume(&head, *kFunction, &name) &&
             !absl::c_contains(kKeywords, name)) {
    names.functions.insert(name);
  }
}

// Adds what `code` declares at namespace scope: with kDefinition only what a
// `{` follows.
void AddDeclarations(std::string_view code, Declaration wanted,
                     DeclaredNames &names) {
  static const absl::NoDestructor<RE2> kNamespace(R"(\bnamespace\b[^;]*$)");
  std::vector<bool> is_namespace;  // each brace that is open
  size_t start = 0;
  for (size_t i = code.find_first_of("{};"); i != std::string_view::npos;
       i = code.find_first_of("{};", start)) {
    std::string_view head = code.substr(start, i - start);
    bool at_namespace_scope = !absl::c_linear_search(is_namespace, false);
    bool opens_namespace =
        code[i] == '{' && RE2::PartialMatch(head, *kNamespace);
    if (at_namespace_scope && !opens_namespace &&
        (code[i] == '{' ||
         (code[i] == ';' && wanted == Declaration::kForward))) {
      AddDeclared(head, names);
    }
    if (code[i] == '{') is_namespace.push_back(opens_namespace);
    if (code[i] == '}' && !is_namespace.empty()) is_namespace.pop_back();
    start = i + 1;
  }
}

bool IsOfTests(std::string_view path) {
  return absl::StrContains(path, "/testonly/") ||
         absl::StrContains(path, "/test/") || path.starts_with("test/") ||
         path.ends_with("_test.cc") || path.ends_with("_test.h");
}

// The names that only files of tests have.
DeclaredNames NamesOfTests(const SourceTree &tree) {
  constexpr std::array<std::string_view, 7> kOurs = {
      "bedrock/",  "bench/", "dcfs/", "examples/",
      "fusewire/", "test/",  "tools/"};
  DeclaredNames tests;
  DeclaredNames others;
  for (const auto &[path, unused] : tree.files()) {
    bool of_tests = IsOfTests(path);
    if (!IsCxxFile(path) || !(IsBelowOneOf(path, kOurs) ||
                              (of_tests && path.starts_with("third_party/")))) {
      continue;
    }
    std::string code = CodeText(tree.Text(path).value_or(""));
    if (of_tests) {
      AddDeclarations(code, Declaration::kForward, tests);
    } else {
      AddDeclarations(code, Declaration::kDefinition, others);
    }
  }
  for (const std::string &name : others.class_templates) {
    tests.class_templates.erase(name);
  }
  for (const std::string &name : others.functions) tests.functions.erase(name);
  return tests;
}

// Refuses each friend that `pattern` finds in `code`, its name in the first
// group, if the last part of the name is one of `names`.
void RefuseFriends(std::string_view path, std::string_view code,
                   const RE2 &pattern, const Names &names,
                   std::vector<Refusal> &refusals) {
  std::string_view rest = code;
  std::string_view name;
  while (RE2::FindAndConsume(&rest, pattern, &name)) {
    size_t colon = name.rfind(':');
    std::string_view last =
        colon == std::string_view::npos ? name : name.substr(colon + 1);
    if (!names.contains(last)) continue;
    std::string_view before = code.substr(0, code.size() - rest.size());
    refusals.emplace_back(
        Phrase::About(
            absl::StrCat(path, ":", 1 + absl::c_count(before, '\n')),
            "has a friend that is a template or a function of a file of "
            "tests: ",
            name),
        Phrase("expose what the test reads through a real feature, such as a "
               "ProtocolEvents hook"),
        Rule("docs/rules/style/no-test-only-things.md"));
  }
}

}  // namespace

std::vector<Refusal> NoTestonlyFriends(const SourceTree &tree) {
  static const absl::NoDestructor<RE2> kTemplateFriend(
      R"(\btemplate\s*<[^;{]*?>\s*friend\s+(?:class|struct)\s+(?:::)?)"
      R"(((?:\w+::)*\w+)\s*;)");
  static const absl::NoDestructor<RE2> kFunctionFriend(
      R"(\bfriend\s+[^;{()]*?((?:\w+::)*\w+)\s*(?:<[^;{()]*>)?\s*\()");
  constexpr std::array<std::string_view, 4> kProduction = {
      "bedrock/", "bench/", "dcfs/", "fusewire/"};
  DeclaredNames names = NamesOfTests(tree);
  std::vector<Refusal> refusals;
  for (const auto &[path, unused] : tree.files()) {
    if (!IsCxxFile(path) || !IsBelowOneOf(path, kProduction) ||
        IsOfTests(path)) {
      continue;
    }
    std::string code = CodeText(tree.Text(path).value_or(""));
    RefuseFriends(path, code, *kTemplateFriend, names.class_templates,
                  refusals);
    RefuseFriends(path, code, *kFunctionFriend, names.functions, refusals);
  }
  return refusals;
}

}  // namespace dcfs
