// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/test_tier_checks.h"

#include <array>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "groundrules/refusal.h"
#include "tools/repo_shape/carried_copies.h"
#include "tools/repo_shape/known_counts.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/repo_shape/starlark.h"

namespace dcfs {
namespace {

constexpr Rule kTierRule("docs/rules/style/test-tiers.md");

// Whether `name` is of a macro whose test runs in a guest.
bool IsGuestTest(std::string_view name) {
  static constexpr std::array<std::string_view, 5> kMacros = {
      "kernel_facts_test", "qemu_cc_test", "qemu_test", "tla_trace_test",
      "wrapped_qemu_cc_test"};
  return absl::c_contains(kMacros, name);
}

bool IsBuildFile(std::string_view path) {
  return BaseName(path) == "BUILD" || BaseName(path) == "BUILD.bazel";
}

bool Gives(const StarlarkNode &call, std::string_view argument) {
  return KeywordArgument(call, argument) != nullptr;
}

bool GivesString(const StarlarkNode &call, std::string_view argument) {
  const StarlarkNode *value = KeywordArgument(call, argument);
  return value != nullptr && value->kind == StarlarkKind::kString;
}

// Whether a test that `def` declares has a tier of its own, whatever `def` is
// given.
bool SetsTier(const StarlarkNode &def) {
  return absl::c_any_of(
      NodesOfKind(def, StarlarkKind::kCall),
      [](const StarlarkNode *absl_nonnull call) {
        return GivesString(*call, "size") &&
               (GivesString(*call, "timeout") ||
                (IsGuestTest(CalledName(*call)) && !Gives(*call, "timeout")));
      });
}

bool TakesSize(const StarlarkNode &def) {
  auto has_parameter = [&def](auto is_wanted) {
    return absl::c_any_of(def.children, [&](const StarlarkNode &child) {
      return child.kind == StarlarkKind::kParameter && is_wanted(child.text);
    });
  };
  return has_parameter([](std::string_view name) { return name == "size"; }) ||
         (has_parameter(
              [](std::string_view name) { return name.starts_with("**"); }) &&
          !SetsTier(def));
}

using StarlarkFiles = absl::btree_map<std::string, StarlarkNode>;

// The names of the macros that take no size. One that is defined twice is not
// of them if either takes a size.
absl::btree_set<std::string> SizelessMacros(const StarlarkFiles &files) {
  // bedrock's macros, whose files are not in this tree, set the size and the
  // timeout themselves.
  absl::btree_set<std::string> macros = {"exec_properties_test",
                                         "guest_margin_test", "memory_test",
                                         "verdict_test"};
  absl::btree_set<std::string> sized;
  for (const auto &[path, file] : files) {
    if (IsBuildFile(path)) continue;
    for (const StarlarkNode *def : NodesOfKind(file, StarlarkKind::kDef)) {
      (TakesSize(*def) ? sized : macros).insert(def->text);
    }
  }
  absl::btree_set<std::string> sizeless;
  absl::c_set_difference(macros, sized,
                         std::inserter(sizeless, sizeless.end()));
  return sizeless;
}

// Whether `call`, of a build file or of a .bzl file, declares a test that has
// to give its tier.
bool DeclaresTest(const StarlarkNode &call, bool is_in_build_file,
                  const absl::btree_set<std::string> &sizeless) {
  if (Gives(call, "**")) return false;
  std::string_view name = CalledName(call);
  bool is_test = name.ends_with("_test");
  if (is_in_build_file) return is_test && !sizeless.contains(name);
  return Gives(call, "name") && (is_test || Gives(call, "size"));
}

// How many tests of `file` do not give their tier.
int CountWithoutTier(std::string_view path, const StarlarkNode &file,
                     const absl::btree_set<std::string> &sizeless) {
  bool is_build_file = IsBuildFile(path);
  return static_cast<int>(absl::c_count_if(
      NodesOfKind(file, StarlarkKind::kCall),
      [&](const StarlarkNode *absl_nonnull call) {
        bool wants_timeout = !IsGuestTest(CalledName(*call));
        bool gives_tier =
            Gives(*call, "size") && Gives(*call, "timeout") == wants_timeout;
        return DeclaresTest(*call, is_build_file, sizeless) && !gives_tier;
      }));
}

}  // namespace

std::vector<Refusal> ExplicitTestTier(const SourceTree &tree) {
  absl::btree_set<std::string> carried = UnmodifiedCopies(tree);
  std::vector<Refusal> refusals;
  StarlarkFiles files;
  for (const auto &[path, text] :
       FilesOf(tree, [&carried](std::string_view path) {
         return (IsBuildFile(path) || path.ends_with(".bzl")) &&
                !carried.contains(path);
       })) {
    absl::StatusOr<StarlarkNode> file = ParseStarlark(text);
    if (file.ok()) {
      files.emplace(path, *std::move(file));
      continue;
    }
    refusals.emplace_back(
        Phrase::About(
            path, "does not parse, so its tests cannot be read: ",
            file.status().ToString(absl::StatusToStringMode::kWithNoExtraData)),
        Phrase("make it valid Starlark"), kTierRule);
  }
  absl::btree_set<std::string> sizeless = SizelessMacros(files);
  FileCounts counts;
  for (const auto &[path, file] : files) {
    int count = CountWithoutTier(path, file, sizeless);
    if (count > 0) counts[path] = count;
  }
  absl::c_move(
      CompareCounts(
          tree, counts,
          {.list = "tools/repo_shape_test_tiers.txt",
           .what = "test target(s) with no explicit size and timeout",
           .fix = "set size and timeout on the test, the tier picked from its "
                  "measured duration",
           .rule = kTierRule}),
      std::back_inserter(refusals));
  return refusals;
}

}  // namespace dcfs
