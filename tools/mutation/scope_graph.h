// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The files to mutate, from the build graph: for a run over every branch of
// what is shipped, in which a new file must be without anyone listing it.
#ifndef DCFS_TOOLS_MUTATION_SCOPE_GRAPH_H_
#define DCFS_TOOLS_MUTATION_SCOPE_GRAPH_H_

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"

namespace dcfs {

// A rule of C++.
struct CppRule {
  std::string name;
  std::string kind;
  bool testonly = false;
  // Its sources and headers that are files of this repository.
  std::vector<std::string> files = {};

  bool shipped() const {
    return (kind == "cc_library" || kind == "cc_binary") && !testonly;
  }
};
// What a query prints with --output=streamed_jsonproto.
absl::StatusOr<std::vector<CppRule>> ParseCppRules(std::string_view text);

struct GraphFile {
  std::string file;
  // The library or binary that the file is of.
  std::string owner;
  // Whose compile command prints the AST of the file: its own, or for a header
  // that of a source that includes it, with the rule of that source.
  std::string compile_source;
  std::string target;

  bool operator==(const GraphFile &) const = default;
};
struct FileProblem {
  std::string file;
  std::string why;

  bool operator==(const FileProblem &) const = default;
};
struct GraphFiles {
  std::vector<GraphFile> files;
  // The files that no rule has, and the headers that no source includes.
  std::vector<FileProblem> problems;
};

// Those of `files` that begin with `prefix` and that something shipped has. A
// file of tests alone is left out without a problem. `read` is what a file
// holds, or none.
GraphFiles FilesToMutate(
    std::span<const CppRule> rules, std::span<const std::string> files,
    std::string_view prefix,
    absl::FunctionRef<std::optional<std::string>(std::string_view)> read);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_SCOPE_GRAPH_H_
