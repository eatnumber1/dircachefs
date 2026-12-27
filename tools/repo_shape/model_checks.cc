// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/model_checks.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/testonly/glob_match.h"
#include "groundrules/refusal.h"
#include "re2/re2.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

constexpr Rule kModelsRule("docs/rules/process/formal-model-everything.md");
constexpr std::string_view kNone = "-";

Refusal RegistryRefusal(const Phrase &what, const Phrase &fix) {
  return {what, fix, kModelsRule};
}

struct Component {
  std::string sources;  // paths and globs, with commas between them
  std::string model;    // a file of formal/, or kNone
  std::string trace;    // the same
};

struct Registry {
  absl::btree_map<std::string, Component> components;
  absl::btree_set<std::string> gaps;  // the components with a `gap:` line
  std::vector<Refusal> refusals;      // the lines that are in neither
};

// Reads `line`, what follows `gap:`, whose number is `number`.
void ReadGap(std::string_view line, int number, Registry &registry) {
  // Fewer words than these do not say why.
  constexpr std::ptrdiff_t kReasonWords = 4;
  std::pair<std::string_view, std::string_view> parts =
      absl::StrSplit(line, absl::MaxSplits('|', 1));
  std::string name(absl::StripAsciiWhitespace(parts.first));
  std::vector<std::string_view> reason = absl::StrSplit(
      parts.second, absl::ByAnyChar(" \t"), absl::SkipWhitespace());
  if (std::ssize(reason) < kReasonWords) {
    registry.refusals.push_back(RegistryRefusal(
        Phrase::About(absl::StrCat(kModelsList, ":", number),
                      "has a gap without a reason for ", name),
        Phrase("write `gap: ", name,
               " | REASON`: why it has no model or no trace spec, with the "
               "evidence")));
  } else if (!registry.gaps.insert(name).second) {
    registry.refusals.push_back(
        RegistryRefusal(Phrase::About(absl::StrCat(kModelsList, ":", number),
                                      "has a second gap for ", name),
                        Phrase("keep one `gap:` line for each component")));
  }
}

void ReadComponent(std::string_view line, int number, Registry &registry) {
  constexpr size_t kFields = 4;
  std::vector<std::string> fields = absl::StrSplit(line, '|');
  for (std::string &field : fields) absl::StripAsciiWhitespace(&field);
  if (fields.size() != kFields || absl::c_linear_search(fields, "")) {
    registry.refusals.push_back(RegistryRefusal(
        Phrase::About(absl::StrCat(kModelsList, ":", number),
                      "has a row that is not `component | sources | model | "
                      "trace spec`, for ",
                      fields.front()),
        Phrase("write four fields, with `-` for none")));
    return;
  }
  std::array<std::string, kFields> all;
  absl::c_move(fields, all.begin());
  auto &[name, sources, model, trace] = all;
  bool is_new = registry.components
                    .try_emplace(name, Component{.sources = std::move(sources),
                                                 .model = std::move(model),
                                                 .trace = std::move(trace)})
                    .second;
  if (is_new) return;
  registry.refusals.push_back(
      RegistryRefusal(Phrase::About(absl::StrCat(kModelsList, ":", number),
                                    "has a second row for ", name),
                      Phrase("keep one row for each component")));
}

Registry ReadRegistry(std::string_view text) {
  Registry registry;
  int number = 0;
  for (std::string_view line : TextLines(text)) {
    ++number;
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.starts_with('#')) continue;
    if (absl::ConsumePrefix(&line, "gap:")) {
      ReadGap(line, number, registry);
    } else {
      ReadComponent(line, number, registry);
    }
  }
  return registry;
}

// Whether a file of `tree`, or a directory, matches `glob`, in which `*` and
// `?` stand for no `/`.
bool HasMatch(const SourceTree &tree, std::string_view glob) {
  std::vector<std::string_view> parts = absl::StrSplit(glob, '/');
  return absl::c_any_of(tree.files(), [&parts](const auto &file) {
    std::vector<std::string_view> names = absl::StrSplit(file.first, '/');
    return names.size() >= parts.size() &&
           std::ranges::equal(
               parts,
               std::ranges::subrange(
                   names.begin(),
                   names.begin() + static_cast<std::ptrdiff_t>(parts.size())),
               GlobMatches);
  });
}

// What is wrong with `module`, which the row of `name` gives for its `kind`, a
// model or a trace spec.
std::optional<Refusal> ModuleProblem(const SourceTree &tree,
                                     std::string_view name,
                                     std::string_view kind,
                                     std::string_view module) {
  static const absl::NoDestructor<RE2> kModule(R"(formal/[^/]+\.tla)");
  if (module == kNone) return std::nullopt;
  if (!RE2::FullMatch(module, *kModule)) {
    return RegistryRefusal(
        Phrase::About(kModelsList, "lists ", name, " with the ", kind, " ",
                      module, ", which is no formal/<module>.tla"),
        Phrase("name a TLA+ module of formal/, or `-` and a `gap:` line"));
  }
  if (!tree.IsFile(module)) {
    return RegistryRefusal(
        Phrase::About(kModelsList, "lists ", name, " with the ", kind, " ",
                      module, ", which does not exist"),
        Phrase("write it, or name the file that exists, or `-` and a `gap:` "
               "line"));
  }
  return std::nullopt;
}

// What is wrong with the files that the row of `name` names.
std::vector<Refusal> FileProblems(const SourceTree &tree, std::string_view name,
                                  const Component &component) {
  std::vector<Refusal> refusals;
  for (std::string_view source : absl::StrSplit(component.sources, ',')) {
    source = absl::StripAsciiWhitespace(source);
    if (HasMatch(tree, source)) continue;
    refusals.push_back(RegistryRefusal(
        Phrase::About(kModelsList, "lists ", name, " with the source ", source,
                      ", which does not exist"),
        Phrase("name the component's files, as a path or a glob")));
  }
  for (const auto &[kind, path] :
       {std::pair<std::string_view, std::string_view>("model", component.model),
        std::pair<std::string_view, std::string_view>("trace spec",
                                                      component.trace)}) {
    std::optional<Refusal> problem = ModuleProblem(tree, name, kind, path);
    if (problem.has_value()) refusals.push_back(*std::move(problem));
  }
  return refusals;
}

// What is wrong with how the model and the trace spec cover `name`, whose files
// are all there.
std::optional<Refusal> CoverProblem(const SourceTree &tree,
                                    std::string_view name,
                                    const Component &component, bool has_gap) {
  if (component.model == kNone && component.trace != kNone) {
    return RegistryRefusal(
        Phrase::About(kModelsList, "lists ", name, " with the trace spec ",
                      component.trace, " but no model for it to extend"),
        Phrase("name the model, or drop the trace spec"));
  }
  if (component.trace == kNone) {
    if (has_gap) return std::nullopt;
    return RegistryRefusal(
        Phrase::About(kModelsList, "lists ", name, " with no ",
                      component.model == kNone ? "model" : "trace spec",
                      " and no gap"),
        Phrase("add it to formal/, in the change of the code or before it, or "
               "give the component a `gap:` line with the reason"));
  }
  std::string_view module = BaseName(component.model);
  module = absl::StripSuffix(module, ".tla");
  std::string extends = TlaExtends(tree.Text(component.trace).value_or(""));
  if (RE2::PartialMatch(
          extends, absl::StrCat(R"(\b)", RE2::QuoteMeta(module), R"(\b)"))) {
    return std::nullopt;
  }
  return RegistryRefusal(
      Phrase::About(kModelsList, "lists ", name, " with the trace spec ",
                    component.trace, ", whose EXTENDS (", extends,
                    ") does not name the model ", module),
      Phrase("make the trace spec extend the model, or name the one that "
             "does"));
}

// The text of a TLA+ file without its comments, which nest, and its strings.
std::string TlaCode(std::string_view text) {
  std::string code;
  int depth = 0;  // of the comments
  while (!text.empty()) {
    size_t taken = 1;
    if (absl::ConsumePrefix(&text, "(*")) {
      ++depth;
      continue;
    }
    if (depth > 0) {
      if (text.starts_with("*)")) {
        --depth;
        taken = 2;
      }
    } else if (text.starts_with(R"(\*)")) {
      taken = text.find('\n');
    } else if (text.starts_with('"')) {
      size_t close = text.find('"', 1);
      taken = close == std::string_view::npos ? close : close + 1;
    } else {
      code.push_back(text.front());
    }
    text.remove_prefix(std::min(taken, text.size()));
  }
  return code;
}

}  // namespace

std::string TlaExtends(std::string_view text) {
  static const absl::NoDestructor<RE2> kExtends(R"((?m)^\s*EXTENDS\s+(.+)$)");
  std::string modules;
  RE2::PartialMatch(TlaCode(text), *kExtends, &modules);
  absl::StripAsciiWhitespace(&modules);
  return modules;
}

std::vector<Refusal> FormalModelRegistry(const SourceTree &tree) {
  Registry registry = ReadRegistry(tree.Text(kModelsList).value_or(""));
  std::vector<Refusal> refusals = std::move(registry.refusals);
  if (registry.components.empty()) {
    refusals.push_back(RegistryRefusal(
        Phrase::About(kModelsList,
                      "lists no component, so it does not say what the models "
                      "cover"),
        Phrase("list each stateful or concurrent component")));
  }
  for (const auto &[name, component] : registry.components) {
    std::vector<Refusal> problems = FileProblems(tree, name, component);
    bool has_gap = registry.gaps.contains(name);
    if (problems.empty()) {
      std::optional<Refusal> problem =
          CoverProblem(tree, name, component, has_gap);
      if (problem.has_value()) {
        problems.push_back(*std::move(problem));
      } else if (has_gap && component.trace != kNone) {
        problems.push_back(RegistryRefusal(
            Phrase::About(kModelsList, "has a gap for ", name,
                          ", which has a model and a trace spec"),
            Phrase("take the `gap:` line off: the list only shrinks")));
      }
    }
    absl::c_move(problems, std::back_inserter(refusals));
  }
  for (const std::string &name : registry.gaps) {
    if (registry.components.contains(name)) continue;
    refusals.push_back(RegistryRefusal(
        Phrase::About(kModelsList, "has a gap for ", name,
                      ", which is no component of the list"),
        Phrase("take the `gap:` line off, or list the component")));
  }
  return refusals;
}

}  // namespace dcfs
