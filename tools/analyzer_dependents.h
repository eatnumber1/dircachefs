// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The untagged targets that depend on the targets of Clang's Static Analyzer
// library (F4024): CI's test driver (tools/ci_test_driver.cc) refuses a run
// that has one, and the presubmit (tools/presubmit_main.cc) refuses a
// range at whose tip there is one, with the same query, the same loop and the
// same text, so that the two cannot disagree: a range was once submitted with a
// green presubmit, and every CI test job then exited 1.
#ifndef DCFS_TOOLS_ANALYZER_DEPENDENTS_H_
#define DCFS_TOOLS_ANALYZER_DEPENDENTS_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The tag of the targets of Clang's Static Analyzer library, which compile
// from source (3,914 actions, 42 minutes on the remote executors): no listing
// and no run of the whole suite includes them but the `static-analyzer` job's,
// which asks for the tag (--tag=llvm_static_analyzer) and has a disk cache of
// their outputs.
inline constexpr std::string_view kAnalyzerTag = "llvm_static_analyzer";

// What a query is run by: the arguments of `bazel` (`query EXPRESSION
// --output=label_kind`) in, the standard output of it out, or why it gave
// none (a failure of any kind: its status is the caller's to recover).
using BazelQuery = absl::FunctionRef<absl::StatusOr<std::string>(
    std::span<const std::string>)>;

// The query of one round of the search: the targets that depend directly on
// the set S (the tagged targets and `found`) and are not in S. The tag filters
// skip tagged targets only, not their dependents: an untagged one would be
// listed and built by every job, compiling LLVM. So is a test_suite that
// `//...` matches: Bazel expands it after the build filter and builds the
// tagged tests it names (run 51184973690: 213 minutes of Clang compiles in
// `fast`); a `manual` suite is skipped by `//...` and not named. Any other
// `manual` target is followed and named, since an untagged target may depend
// on it. A genquery and style_findings (clang-tidy over generated headers) are
// not followed.
std::string UntaggedDependentsQuery(std::span<const std::string> found);

// The untagged targets that depend on the analyzer's library, or on a target
// that does, each named once, in the order found, or the status of the query
// that failed: a failed query is no answer, never an empty one. The rounds go
// on until one finds nothing new: a chain costs one query for each layer, and
// every layer is named at once. A generated file is followed, since an untagged
// rule may read it, and not named: it carries no tags, and its rule is tagged
// or is itself named.
absl::StatusOr<std::vector<std::string>> FindUntaggedDependents(
    BazelQuery query);

// What a refusal says of the targets `named`, and the fix it gives.
std::string UntaggedDependentsProblem(std::span<const std::string> named);
std::string_view UntaggedDependentsFix();

}  // namespace dcfs

#endif  // DCFS_TOOLS_ANALYZER_DEPENDENTS_H_
