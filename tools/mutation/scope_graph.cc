// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/scope_graph.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "re2/re2.h"
#include "simdjson.h"

namespace dcfs {
namespace {

using ReadFile =
    absl::FunctionRef<std::optional<std::string>(std::string_view)>;

// The path from the root of the tree. A label of another repository is no file.
std::optional<std::string> FileOfLabel(std::string_view label) {
  static const absl::NoDestructor<RE2> kOwn("//([^:]*):(.+)");
  std::string package;
  std::string name;
  if (!RE2::FullMatch(label, *kOwn, &package, &name)) return std::nullopt;
  return package.empty() ? name : absl::StrCat(package, "/", name);
}

void ReadAttribute(simdjson::dom::element attribute, CppRule &rule) {
  std::string_view name;
  if (attribute.at_key("name").get(name) != simdjson::SUCCESS) return;
  bool flag = false;
  if (name == "testonly" &&
      attribute.at_key("booleanValue").get(flag) == simdjson::SUCCESS) {
    rule.testonly = flag;
  }
  simdjson::dom::array labels;
  if ((name != "srcs" && name != "hdrs") ||
      attribute.at_key("stringListValue").get(labels) != simdjson::SUCCESS) {
    return;
  }
  for (simdjson::dom::element each : labels) {
    std::string_view label;
    if (each.get(label) != simdjson::SUCCESS) continue;
    std::optional<std::string> file = FileOfLabel(label);
    if (file.has_value()) rule.files.push_back(*std::move(file));
  }
}

// Whether `source` includes the header, itself or through other headers.
bool Includes(std::string_view source, std::string_view header, ReadFile read) {
  static const absl::NoDestructor<RE2> kInclude(
      R"re((?m)^[ \t]*#[ \t]*include[ \t]*"((?:bedrock|dcfs|fusewire)/[^"]+)")re");
  absl::btree_set<std::string> seen;
  std::vector<std::string> left = {std::string(source)};
  while (!left.empty()) {
    std::string text = read(left.back()).value_or("");
    left.pop_back();
    std::string_view rest = text;
    std::string name;
    while (RE2::FindAndConsume(&rest, *kInclude, &name)) {
      if (name == header) return true;
      if (seen.insert(name).second) left.push_back(name);
    }
  }
  return false;
}

// The first source that includes the header, with its rule: those of the
// header's own rules first, each in the order of the names.
std::optional<std::pair<std::string, std::string>> IncluderOf(
    std::string_view header, std::span<const CppRule> rules, ReadFile read) {
  std::vector<std::tuple<bool, std::string, std::string>> sources;
  for (const CppRule &rule : rules) {
    if (!rule.shipped()) continue;
    bool other = !absl::c_contains(rule.files, header);
    for (const std::string &file : rule.files) {
      if (absl::EndsWith(file, ".cc")) {
        sources.emplace_back(other, rule.name, file);
      }
    }
  }
  absl::c_sort(sources);
  for (const auto &[other, rule, source] : sources) {
    if (Includes(source, header, read)) return std::pair(rule, source);
  }
  return std::nullopt;
}

// The shipped rule that has the file, a library before a binary.
const CppRule *absl_nullable OwnerOf(
    std::span<const CppRule *absl_nonnull const> rules) {
  const CppRule *owner = nullptr;
  auto place = [](const CppRule &rule) {
    return std::pair(rule.kind != "cc_library", std::string_view(rule.name));
  };
  for (const CppRule *rule : rules) {
    if (!rule->shipped()) continue;
    if (owner == nullptr || place(*rule) < place(*owner)) owner = rule;
  }
  return owner;
}

}  // namespace

absl::StatusOr<std::vector<CppRule>> ParseCppRules(std::string_view text) {
  std::vector<CppRule> rules;
  simdjson::dom::parser parser;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    simdjson::dom::element target;
    if (parser.parse(line.data(), line.size()).get(target) !=
        simdjson::SUCCESS) {
      return InternalErrorBuilder() << "a line of the query is not JSON";
    }
    std::string_view name;
    std::string_view kind;
    if (target.at_pointer("/rule/name").get(name) != simdjson::SUCCESS ||
        target.at_pointer("/rule/ruleClass").get(kind) != simdjson::SUCCESS) {
      continue;
    }
    CppRule &rule = rules.emplace_back(std::string(name), std::string(kind));
    simdjson::dom::array attributes;
    if (target.at_pointer("/rule/attribute").get(attributes) !=
        simdjson::SUCCESS) {
      continue;
    }
    for (simdjson::dom::element attribute : attributes) {
      ReadAttribute(attribute, rule);
    }
  }
  return rules;
}

namespace {

// Adds the file to `out`, or the problem with it.
void AddFile(const std::string &file, std::span<const CppRule> rules,
             ReadFile read, GraphFiles &out) {
  std::vector<const CppRule *> of;
  for (const CppRule &rule : rules) {
    if (absl::c_contains(rule.files, file)) of.push_back(&rule);
  }
  if (of.empty()) {
    out.problems.push_back({.file = file,
                            .why = "no rule owns it (no srcs or hdrs of a "
                                   "library, binary or test names it)"});
    return;
  }
  const CppRule *owner = OwnerOf(of);
  if (owner == nullptr) return;
  std::optional<std::pair<std::string, std::string>> compiled(
      std::in_place, owner->name, file);
  if (absl::EndsWith(file, ".h")) compiled = IncluderOf(file, rules, read);
  if (!compiled.has_value()) {
    out.problems.push_back(
        {.file = file,
         .why = absl::StrCat("a header of ", owner->name,
                             " that no source of a library or binary "
                             "includes")});
    return;
  }
  out.files.push_back({.file = file,
                       .owner = owner->name,
                       .compile_source = compiled->second,
                       .target = compiled->first});
}

}  // namespace

GraphFiles FilesToMutate(std::span<const CppRule> rules,
                         std::span<const std::string> files,
                         std::string_view prefix, ReadFile read) {
  std::vector<std::string> sorted(files.begin(), files.end());
  absl::c_sort(sorted);
  GraphFiles out;
  for (const std::string &file : sorted) {
    if (absl::StartsWith(file, prefix) &&
        (absl::EndsWith(file, ".cc") || absl::EndsWith(file, ".h"))) {
      AddFile(file, rules, read, out);
    }
  }
  return out;
}

}  // namespace dcfs
