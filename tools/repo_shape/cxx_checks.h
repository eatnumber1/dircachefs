// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of our C++ that read its text, where clang-tidy and clang-query
// do not see what the rule is about: a macro, a comment, a file that no target
// compiles. Each returns what is wrong with the tree, and nothing if its rule
// holds.
#ifndef DCFS_TOOLS_REPO_SHAPE_CXX_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_CXX_CHECKS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// The binary we ship is the one we test, so no check or log is compiled out of
// it: no DLOG, DVLOG, DCHECK or their kin.
std::vector<Refusal> DebugLogging(const SourceTree &tree);

// A std type is not spelled through Abseil's alias of it.
std::vector<Refusal> AbslStdAliases(const SourceTree &tree);

// absl::Status and absl::StatusOr are must-use already, so no [[nodiscard]]
// stands before one.
std::vector<Refusal> NodiscardOnStatus(const SourceTree &tree);

// The pragma that silences -Wunsafe-buffer-usage stands in bedrock/span_of.h
// alone.
std::vector<Refusal> UnsafeBufferPragma(const SourceTree &tree);

// No name of the product's code begins with `Dcfs`.
std::vector<Refusal> ProjectPrefix(const SourceTree &tree);

// The Status macros are used by their short names, but for the uses that
// tools/repo_shape_absl_macros.txt counts.
std::vector<Refusal> AbslPrefixedStatusMacros(const SourceTree &tree);

// A node_hash_map or node_hash_set says in a comment, on its line or just above
// it, why the keys must keep their address.
std::vector<Refusal> NodeHashWithoutReason(const SourceTree &tree);

// Only the syscall wrappers use errno, but for the uses that
// tools/repo_shape_errno.txt counts.
std::vector<Refusal> ErrnoOutsideWrappers(const SourceTree &tree);

// The product's code does not name one backing file system, but for the files
// that hold such choices and the lines that
// tools/repo_shape_filesystem_choices.txt counts.
std::vector<Refusal> FilesystemChoices(const SourceTree &tree);

// Our code and scripts take no random number that they could not say
// beforehand, but for the files of tools/repo_shape_unseeded.txt, each with its
// reason. A standard engine made without a seed has a fixed one.
std::vector<Refusal> UnseededRandom(const SourceTree &tree);

// A local buffer that is sized once is an absl::FixedArray, but for those that
// tools/repo_shape_fixed_arrays.txt counts.
std::vector<Refusal> FixedArrays(const SourceTree &tree);

// No comment and no name of the product's code gives tests as the reason for
// it.
std::vector<Refusal> NoTestOnlyComments(const SourceTree &tree);

// What the checks of bedrock that read one file refuse of the code of dcfs/
// and tools/, but for the tests and for the checks that are here too with a
// list of exceptions. A new one of them arrives with its pin.
std::vector<Refusal> SharedSourceChecks(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_CXX_CHECKS_H_
