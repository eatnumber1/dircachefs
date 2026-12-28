// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/refusal_checks.h"

#include <array>
#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/repo_shape/markdown_text.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/repo_shape/starlark.h"

namespace dcfs {
namespace {

constexpr Rule kBazelRule("docs/rules/style/bazel-style.md");
constexpr std::string_view kRefusalFunction = "_refusal";

// The packages, by their directories.
constexpr std::array<std::string_view, 5> kPackages = {
    "formal", "test/qemu", "third_party/linux", "third_party/tlaplus", "tools"};

std::string RefusalsFile(std::string_view package) {
  return absl::StrCat(package, "/refusals.bzl");
}

std::string Place(std::string_view path, const StarlarkNode &node) {
  return absl::StrCat(path, ":", node.line);
}

// The arguments that the docstring of the function `macro` of the .bzl file
// `text` documents: the lines `NAME: ...` below `Args:`, at the indentation of
// the first.
absl::btree_set<std::string> DocumentedArguments(std::string_view text,
                                                 std::string_view macro) {
  static const absl::NoDestructor<RE2> kSection(R"((?ms)^ *Args:\n\n*(.*))");
  static const absl::NoDestructor<RE2> kLine(R"(( *)(?:(\w+):)?.*)");
  absl::btree_set<std::string> arguments;
  absl::StatusOr<StarlarkNode> file = ParseStarlark(text);
  // ExplicitTestTier reports a file that does not parse.
  StarlarkNode block = file.ok() ? *std::move(file) : StarlarkNode();
  for (const StarlarkNode &statement : block.children) {
    if (statement.kind != StarlarkKind::kDef || statement.text != macro) {
      continue;
    }
    std::string_view section;
    std::string_view first;
    RE2::PartialMatch(statement.children.back().children.front().text,
                      *kSection, &section);
    RE2::PartialMatch(section, *kLine, &first);
    for (std::string_view line : TextLines(section)) {
      std::string_view indentation;
      std::string argument;
      RE2::FullMatch(line, *kLine, &indentation, &argument);
      if (!line.empty() && indentation.size() < first.size()) break;
      if (indentation.size() == first.size()) arguments.insert(argument);
    }
  }
  return arguments;
}

// What is wrong with the rule `text` that the X_refusal `function` cites at
// `place`, if anything.
std::optional<Refusal> RuleRefusal(const SourceTree &tree,
                                   std::string_view function,
                                   std::string_view place,
                                   std::string_view text) {
  static const absl::NoDestructor<RE2> kFile(R"(([^ ,#]*)(?:#([^ ,]*))?)");
  static const absl::NoDestructor<RE2> kSection(R"re(, "(.*?)"*$)re");
  std::string path;
  std::string anchor;
  std::string section;
  std::string_view rest = text;
  RE2::Consume(&rest, *kFile, &path, &anchor);
  RE2::PartialMatch(rest, *kSection, &section);
  bool is_bzl = path.ends_with(".bzl");
  if (!tree.IsFile(path) || (!is_bzl && !path.ends_with(".md"))) {
    return Refusal(
        Phrase::About(place, "has ", function, " cite ", path,
                      ", which is not a .md or .bzl file of the "
                      "tree"),
        Phrase("cite a file of the tree that states the requirement"),
        kBazelRule);
  }
  std::string_view cited = tree.Text(path).value_or("");
  if (!anchor.empty() && !MarkdownAnchors(cited).contains(anchor)) {
    return Refusal(Phrase::About(place, "has ", function, " cite ", path, "#",
                                 anchor, ", which names no heading or anchor"),
                   Phrase("cite an anchor that the file has"), kBazelRule);
  }
  if (section.empty()) return std::nullopt;
  if (is_bzl) {
    std::string macro;
    std::string argument;
    RE2::FullMatch(section, R"((\w+): (\w+))", &macro, &argument);
    if (DocumentedArguments(cited, macro).contains(argument)) {
      return std::nullopt;
    }
  } else if (absl::c_any_of(
                 MarkdownHeadings(cited), [&section](std::string_view heading) {
                   return absl::ConsumePrefix(&heading, section) &&
                          (heading.empty() || heading.starts_with(" ("));
                 })) {
    return std::nullopt;
  }
  return Refusal(
      Phrase::About(place, "has ", function, " cite ", path,
                    ", which has no \"", section, "\""),
      Phrase("quote a heading of the Markdown file, or `macro: arg` of an "
             "argument that the macro's docstring documents"),
      kBazelRule);
}

// What is wrong with the `returned` statement of the X_refusal `function` of
// the file `path`, if anything.
std::optional<Refusal> ReturnRefusal(const SourceTree &tree,
                                     std::string_view path,
                                     std::string_view function,
                                     const StarlarkNode &returned) {
  if (returned.children.empty()) return std::nullopt;
  const StarlarkNode &value = returned.children.front();
  if (value.kind == StarlarkKind::kConstant && value.text == "None") {
    return std::nullopt;
  }
  std::string place = Place(path, value);
  if (value.kind != StarlarkKind::kCall ||
      value.children.front().kind != StarlarkKind::kName ||
      value.children.front().text != "refusal") {
    return Refusal(
        Phrase::About(place, "has ", function,
                      " return something other than a refusal() call"),
        Phrase("return refusal(what, fix, rule) with what is wrong, what the "
               "author changes and the file that states the requirement"),
        kBazelRule);
  }
  constexpr size_t kNodes = 4;  // the function and its three arguments
  const StarlarkNode &rule = value.children.back();
  if (value.children.size() != kNodes || rule.kind == StarlarkKind::kKeyword) {
    return Refusal(Phrase::About(place, "has ", function,
                                 " pass refusal() other than three "
                                 "positional arguments"),
                   Phrase("pass what, fix and rule, in that order"),
                   kBazelRule);
  }
  if (rule.kind != StarlarkKind::kString) {
    return Refusal(
        Phrase::About(place, "has ", function,
                      " pass a rule that is not a string literal"),
        Phrase("write the rule as a string literal, so that this check can "
               "read it"),
        kBazelRule);
  }
  return RuleRefusal(tree, function, place, rule.text);
}

Refusal DoesNotParse(std::string_view path, const absl::Status &error) {
  return {
      Phrase::About(path, "does not parse, so its refusals cannot be read: ",
                    error.ToString(absl::StatusToStringMode::kWithNoExtraData)),
      Phrase("make it valid Starlark"), kBazelRule};
}

// What is wrong with the returns of `def`, an X_refusal of the file `path`.
std::vector<Refusal> ReturnRefusals(const SourceTree &tree,
                                    std::string_view path,
                                    const StarlarkNode &def) {
  std::vector<Refusal> refusals;
  for (const StarlarkNode *returned : NodesOfKind(def, StarlarkKind::kReturn)) {
    std::optional<Refusal> refusal =
        ReturnRefusal(tree, path, def.text, *returned);
    if (refusal.has_value()) refusals.push_back(*std::move(refusal));
  }
  return refusals;
}

// The package that the file `path` is in, if it is one of kPackages: a
// directory below one that has no build file belongs to it.
std::optional<std::string_view> PackageOf(const SourceTree &tree,
                                          std::string_view path) {
  std::string_view directory = path;
  while (absl::StrContains(directory, '/')) {
    directory = directory.substr(0, directory.rfind('/'));
    if (absl::c_contains(kPackages, directory)) return directory;
    if (tree.IsFile(absl::StrCat(directory, "/BUILD")) ||
        tree.IsFile(absl::StrCat(directory, "/BUILD.bazel"))) {
      return std::nullopt;
    }
  }
  return std::nullopt;
}

// Whether a .bzl file of one of kPackages loads a refusals.bzl by `label`.
bool IsRefusalsLabel(std::string_view label) {
  return label == ":refusals.bzl" ||
         label == "@bedrock//test/qemu:refusals.bzl" ||
         absl::c_any_of(kPackages, [label](std::string_view package) {
           return label == absl::StrCat("//", package, ":refusals.bzl");
         });
}

// The nodes of `scope` that give a value to a name: a kDef, a kParameter, or a
// kName that an assignment or a loop sets.
std::vector<const StarlarkNode *absl_nonnull> Bindings(
    const StarlarkNode &scope) {
  std::vector<const StarlarkNode *absl_nonnull> bindings =
      NodesOfKind(scope, StarlarkKind::kDef);
  absl::c_move(NodesOfKind(scope, StarlarkKind::kParameter),
               std::back_inserter(bindings));
  for (StarlarkKind kind : {StarlarkKind::kAssign, StarlarkKind::kFor}) {
    for (const StarlarkNode *setter : NodesOfKind(scope, kind)) {
      absl::c_move(NodesOfKind(setter->children.front(), StarlarkKind::kName),
                   std::back_inserter(bindings));
    }
  }
  return bindings;
}

// The fail() calls of one .bzl file.
class FailCalls {
 public:
  FailCalls(std::string_view path, const StarlarkNode &file)
      : path_(path), file_(file) {}

  std::vector<Refusal> Judge() && {
    ReadLoads();
    JudgeBindings();
    JudgeValues();
    JudgeCalls();
    return std::move(refusals_);
  }

 private:
  // Reads which refusals the file loads. An alias hides which one is called.
  void ReadLoads() {
    for (const StarlarkNode *load : CallsOf(file_, "load")) {
      if (!absl::c_any_of(load->children, [](const StarlarkNode &label) {
            return IsRefusalsLabel(label.text);
          })) {
        continue;
      }
      for (const StarlarkNode &loaded : load->children) {
        if (loaded.kind == StarlarkKind::kKeyword) {
          Refuse(*load,
                 Phrase("load it by its own name, so that a reader sees which "
                        "refusal fail() takes"),
                 "loads ", loaded.children.front().text,
                 " from refusals.bzl under the alias ", loaded.text);
        } else if (loaded.text.ends_with(kRefusalFunction)) {
          loaded_.insert(loaded.text);
        }
      }
    }
  }

  void JudgeBindings() {
    for (const StarlarkNode *binding : Bindings(file_)) {
      if (!loaded_.contains(binding->text)) continue;
      Refuse(*binding,
             Phrase("give the parameter, variable or function another name"),
             "rebinds ", binding->text, ", which it loads from refusals.bzl");
    }
  }

  void JudgeValues() {
    absl::btree_set<const StarlarkNode *> called;
    for (const StarlarkNode *call : CallsOf(file_, "fail")) {
      called.insert(&call->children.front());
    }
    for (const StarlarkNode *name : NodesOfKind(file_, StarlarkKind::kName)) {
      if (name->text != "fail" || called.contains(name)) continue;
      Refuse(*name, Phrase("call fail() directly with a refusal"),
             "uses fail as a value, not a call");
    }
  }

  void JudgeCalls() {
    // An inner def comes after the one around it.
    absl::btree_map<const StarlarkNode *, const StarlarkNode *> scopes;
    for (const StarlarkNode *def : NodesOfKind(file_, StarlarkKind::kDef)) {
      for (const StarlarkNode *call : CallsOf(*def, "fail")) {
        scopes[call] = def;
      }
    }
    for (const StarlarkNode *call : CallsOf(file_, "fail")) {
      auto scope = scopes.find(call);
      JudgeCall(*call, scope == scopes.end() ? file_ : *scope->second);
    }
  }

  // Judges a call in `scope`, a def or the file.
  void JudgeCall(const StarlarkNode &call, const StarlarkNode &scope) {
    Phrase fix(
        "pass fail() an X_refusal of the package's refusals.bzl (`r = "
        "x_refusal(...)`, `if r: fail(r)`), so that the message says how to "
        "fix it");
    if (path_ == "test/qemu/refusals.bzl") {
      if (scope.text == "refusal") return;
      Refuse(call, fix, "calls fail() outside refusal()");
    } else if (path_.ends_with("/refusals.bzl")) {
      Refuse(call, fix, "calls fail() in a refusals file");
    } else if (call.children.size() != 2 ||
               !IsRefusal(call.children.back(), scope)) {
      Refuse(call, fix, "calls fail() with something but a refusal");
    }
  }

  // Whether `value` is a call of a loaded refusal, or a variable that each
  // binding in `scope` sets to one.
  bool IsRefusal(const StarlarkNode &value, const StarlarkNode &scope) const {
    if (value.kind != StarlarkKind::kName) return IsLoadedCall(value);
    std::vector<const StarlarkNode *absl_nonnull> bindings = Bindings(scope);
    auto is_bound = [&value](const StarlarkNode *absl_nonnull node) {
      return node->text == value.text;
    };
    auto sets_refusal = [&](const StarlarkNode *absl_nonnull node) {
      return is_bound(&node->children.front()) && node->text == "=" &&
             IsLoadedCall(node->children.back());
    };
    auto good = absl::c_count_if(NodesOfKind(scope, StarlarkKind::kAssign),
                                 sets_refusal);
    return good > 0 && good == absl::c_count_if(bindings, is_bound);
  }

  bool IsLoadedCall(const StarlarkNode &value) const {
    return value.kind == StarlarkKind::kCall &&
           value.children.front().kind == StarlarkKind::kName &&
           loaded_.contains(value.children.front().text);
  }

  template <typename... Rest>
  void Refuse(const StarlarkNode &node, const Phrase &fix, Literal what,
              const Rest &...rest) {
    refusals_.emplace_back(Phrase::About(Place(path_, node), what, rest...),
                           fix, kBazelRule);
  }

  std::string_view path_;
  const StarlarkNode &file_;
  absl::btree_set<std::string> loaded_;  // the names of the refusals
  std::vector<Refusal> refusals_;
};

}  // namespace

std::vector<Refusal> RefusalClause(const SourceTree &tree) {
  std::vector<Refusal> refusals;
  for (std::string_view package : kPackages) {
    std::string path = RefusalsFile(package);
    absl::StatusOr<StarlarkNode> file =
        ParseStarlark(tree.Text(path).value_or(""));
    if (!file.ok()) {
      refusals.push_back(DoesNotParse(path, file.status()));
      continue;
    }
    for (const StarlarkNode &statement : file->children) {
      if (statement.kind == StarlarkKind::kDef &&
          statement.text.ends_with(kRefusalFunction)) {
        absl::c_move(ReturnRefusals(tree, path, statement),
                     std::back_inserter(refusals));
      }
    }
  }
  return refusals;
}

std::vector<Refusal> FailTakesRefusals(const SourceTree &tree) {
  std::vector<Refusal> refusals;
  for (const auto &[path, text] : FilesOf(tree, [&tree](std::string_view path) {
         return path.ends_with(".bzl") && PackageOf(tree, path).has_value();
       })) {
    absl::StatusOr<StarlarkNode> file = ParseStarlark(text);
    if (file.ok()) {
      absl::c_move(FailCalls(path, *file).Judge(),
                   std::back_inserter(refusals));
    } else {
      refusals.push_back(DoesNotParse(path, file.status()));
    }
  }
  return refusals;
}

}  // namespace dcfs
