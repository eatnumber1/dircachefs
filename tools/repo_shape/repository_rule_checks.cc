// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/repository_rule_checks.h"

#include <iterator>
#include <ranges>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/repo_shape/starlark.h"

namespace dcfs {
namespace {

constexpr Rule kBazelRule("docs/rules/style/bazel-style.md");

// Whether `value` is `CONTEXT.repo_metadata(reproducible = True)`.
bool IsReproducibleMetadata(const StarlarkNode &value,
                            std::string_view context) {
  if (value.kind != StarlarkKind::kCall ||
      CalledName(value) != "repo_metadata") {
    return false;
  }
  const StarlarkNode &function = value.children.front();
  const StarlarkNode *reproducible = KeywordArgument(value, "reproducible");
  return function.kind == StarlarkKind::kAttribute &&
         function.children.front().text == context && reproducible != nullptr &&
         reproducible->text == "True";
}

// Whether the one return of `def` is its last statement and gives reproducible
// metadata.
bool ReturnsReproducible(const StarlarkNode &def) {
  const StarlarkNode &last = def.children.back().children.back();
  return last.kind == StarlarkKind::kReturn && !last.children.empty() &&
         NodesOfKind(def, StarlarkKind::kReturn).size() == 1 &&
         IsReproducibleMetadata(last.children.front(),
                                def.children.front().text);
}

// Whether the def of the kBlock `file` that `rule` names as its implementation
// gives reproducible metadata.
bool IsReproducible(const StarlarkNode &file, const StarlarkNode &rule) {
  const StarlarkNode *implementation = KeywordArgument(rule, "implementation");
  return implementation != nullptr &&
         absl::c_any_of(file.children, [&](const StarlarkNode &statement) {
           return statement.kind == StarlarkKind::kDef &&
                  statement.text == implementation->text &&
                  ReturnsReproducible(statement);
         });
}

// Whether the comment that ends above `line`, counted from 1, has a reason.
bool HasReasonAbove(const std::vector<std::string_view> &lines, int line) {
  static const absl::NoDestructor<RE2> kReason(
      R"(\s*# not reproducible:\s*\S.*)");
  static const absl::NoDestructor<RE2> kComment(R"(\s*#.*)");
  for (std::string_view above :
       std::views::reverse(std::views::take(lines, line - 1))) {
    if (RE2::FullMatch(above, *kReason)) return true;
    if (!RE2::FullMatch(above, *kComment)) return false;
  }
  return false;
}

std::vector<Refusal> RefusalsOf(const SourceFile &source) {
  absl::StatusOr<StarlarkNode> file = ParseStarlark(source.text);
  if (!file.ok()) {
    return {Refusal(
        Phrase::About(
            source.path,
            "does not parse, so its repository rules cannot be "
            "read: ",
            file.status().ToString(absl::StatusToStringMode::kWithNoExtraData)),
        Phrase("make it valid Starlark"), kBazelRule)};
  }
  std::vector<Refusal> refusals;
  std::vector<std::string_view> lines = TextLines(source.text);
  for (const StarlarkNode *rule : CallsOf(*file, "repository_rule")) {
    if (IsReproducible(*file, *rule) || HasReasonAbove(lines, rule->line)) {
      continue;
    }
    refusals.emplace_back(
        Phrase::About(absl::StrCat(source.path, ":", rule->line),
                      "defines a repository rule whose implementation does "
                      "not return repo_metadata(reproducible = True)"),
        Phrase("return rctx.repo_metadata(reproducible = True) from it, or put "
               "`# not reproducible: REASON` (what it reads of the host) "
               "directly above the repository_rule call"),
        kBazelRule);
  }
  return refusals;
}

}  // namespace

std::vector<Refusal> RepositoryRulesReproducible(const SourceTree &tree) {
  std::vector<Refusal> refusals;
  for (const SourceFile &source : FilesOf(tree, [](std::string_view path) {
         return path.ends_with(".bzl");
       })) {
    if (!absl::StrContains(source.text, "repository_rule")) continue;
    absl::c_move(RefusalsOf(source), std::back_inserter(refusals));
  }
  return refusals;
}

}  // namespace dcfs
