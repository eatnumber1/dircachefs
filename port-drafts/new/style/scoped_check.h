// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The style checks over some files or targets, for the inner loop
// (`bazel run //tools:style_check`): which translation units the style aspect
// (tools/style_checks.bzl) analyses for them, and which files are judged.
#ifndef DCFS_TOOLS_STYLE_SCOPED_CHECK_H_
#define DCFS_TOOLS_STYLE_SCOPED_CHECK_H_

#include <compare>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "bedrock/subprocess.h"

namespace dcfs {

struct TranslationUnit {
  std::string target;  // the label
  std::string path;    // below the workspace

  friend auto operator<=>(const TranslationUnit &,
                          const TranslationUnit &) = default;
};

struct CheckPlan {
  std::vector<std::string> targets;
  std::vector<TranslationUnit> units;
  absl::btree_set<std::string> scope;  // the files to judge
};

// The labels `bazel query` gives for an expression.
using LabelQuery = absl::FunctionRef<absl::StatusOr<std::vector<std::string>>(
    std::string_view expression)>;

// The plan for `args`, each a path below `workspace` of a .cc or .h file or
// the label of a C++ target. A .cc file runs its own translation unit; a
// header, or a target, those of the target. A file is judged alone; a target
// judges every file it lists.
absl::StatusOr<CheckPlan> PlanCheck(std::span<const std::string> args,
                                    std::string_view workspace,
                                    LabelQuery query);

// The arguments of the `bazel build` that analyses the plan's units.
std::vector<std::string> BuildArguments(const CheckPlan &plan);

// Where the aspect writes the clang-tidy output of each unit.
std::vector<std::string> TidyOutputs(std::string_view bin_directory,
                                     std::span<const TranslationUnit> units);

// The gate that every Bazel client of `workspace` goes through
// (tools/agents/bazel_gate.py), run by the program `python`.
std::vector<std::string> GateCommand(std::string_view python,
                                     std::string_view workspace);

// Runs the Bazel command `args` in `workspace` through `gate`, and returns its
// standard output if `capture` collects that. Any exit but 0 is an error, the
// gate's own refusal too.
absl::StatusOr<std::string> RunBazel(std::span<const std::string> gate,
                                     std::string_view workspace,
                                     std::span<const std::string> args,
                                     Capture capture);

}  // namespace dcfs

#endif  // DCFS_TOOLS_STYLE_SCOPED_CHECK_H_
