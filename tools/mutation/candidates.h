// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every mutant of the code, from which a run takes its own.
#ifndef DCFS_TOOLS_MUTATION_CANDIDATES_H_
#define DCFS_TOOLS_MUTATION_CANDIDATES_H_

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "tools/command_runner.h"
#include "tools/mutation/cpp_arid.h"
#include "tools/mutation/cpp_mutants.h"
#include "tools/mutation/cpp_operators.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/program_host.h"
#include "tools/mutation/scope_graph.h"
#include "tools/mutation/tla_rules.h"

namespace dcfs {

// The paths of tla_scope.txt, which has a line `module PATH` for each.
absl::StatusOr<std::vector<std::string>> ParseTlaScope(std::string_view text);

// What both languages need.
struct CandidateContext {
  std::string workspace;
  // If not empty, only what these commits touch has mutants.
  std::string changed;
  CommandRunner &git;
  absl::FunctionRef<void(std::string_view)> log;
};

struct TlaCandidateInput {
  std::span<const std::string> modules;
  const TlaAridRules &arid;
  std::span<const std::vector<std::string>> sets;
};
// The modules are read as text: no Bazel runs. One that is not there is
// skipped, and the log says so.
absl::StatusOr<std::vector<PlannedMutant>> TlaCandidates(
    const CandidateContext &context, const TlaCandidateInput &input);

// A file of C++ with the rule whose compile command prints its AST.
struct CppCandidateFile {
  GraphFile file;
  CppFunctionRules rules = {};
};

// The shipped files whose paths begin with `prefix`, each with every function.
struct GraphScope {
  std::vector<CppCandidateFile> files;
  std::vector<FileProblem> problems;
};
absl::StatusOr<GraphScope> ScopeFromGraph(ProgramHost &host,
                                          std::span<const std::string> bazel,
                                          const std::string &workspace,
                                          std::string_view prefix);

struct CppCandidateInput {
  ProgramHost &host;
  std::span<const std::string> bazel;  // the gate, and the Bazel that it runs
  std::span<const CppCandidateFile> files;
  const CppAridRules &arid;
  std::span<const CppOperator> operators;
};
struct CppCandidateList {
  std::vector<PlannedMutant> mutants;
  // The files of which clang gave no functions.
  std::vector<FileProblem> problems;
  SkippedCounts skipped;
};
// The error is one of Bazel: a build, a download, or a file that no action
// compiles.
absl::StatusOr<CppCandidateList> CppCandidates(const CandidateContext &context,
                                               const CppCandidateInput &input);

// The arguments with which the action of `actions`, what `bazel aquery
// --output=jsonproto` prints, compiles the source, without those that name its
// outputs. An aquery has the actions of every configuration, and the generated
// headers are only in that of `bin`, bazel-out/CONFIG/bin.
absl::StatusOr<std::vector<std::string>> CompileArguments(
    std::string_view actions, std::string_view bin, std::string_view source);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_CANDIDATES_H_
