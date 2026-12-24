// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The shapes of the requests the kernel's fs/fuse client sends, read from its
// source: what a function-local `struct fuse_args` holds when it reaches the
// funnel. Clang's CFG with our own transfer functions (not the Static
// Analyzer); whatever the analysis cannot attribute makes the fields it may
// touch Top, which yields a "not derived" row. The design and its soundness
// obligations O1 to O8: docs/plan/notes/
// kernel-as-fuse-specification-2026-12-21.md, "The sound extractor".
#ifndef TOOLS_FUSE_EXTRACT_ANALYSIS_H_
#define TOOLS_FUSE_EXTRACT_ANALYSIS_H_

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "clang/AST/ASTContext.h"
#include "clang/Frontend/ASTUnit.h"

namespace dcfs {

struct SliceOptions {
  // The post-funnel stages (O8): functions the funnel calls on the object
  // before the transport copies it, whose stores a later, transport stage
  // models. A call of one is not analysed: it marks the rows of the sends
  // after it `compat=adjusted` (the kernel's fuse_adjust_compat). Each must be
  // defined in the units given.
  absl::btree_set<std::string> stages = {};
  // The funnel members that wait for the reply before they return (by name,
  // per kernel: v6.12's and v6.18's __fuse_simple_request, v7.3's
  // fuse_chan_send): a send of a local root is derived only when one of
  // them makes it, for any other request outlives the call. Each must be
  // defined in the units given.
  absl::btree_set<std::string> synchronous;
};

// The rows of one kernel, sorted and unique, from every unit of its fs/fuse
// (O6: all of them, or a callee's body may be missing). `root` is the prefix
// stripped from file names. A function with a kind of C the analysis has not
// been written for (kinds.h) is a row that names it. Fails when a member of
// `options.synchronous` or `options.stages` is defined in no unit, or when a
// unit is not plain C (a language option kinds.h does not list).
absl::StatusOr<std::vector<std::string>> KernelRows(
    std::string_view kernel, std::span<clang::ASTContext *const> units,
    std::string_view root, const SliceOptions &options);

// The parse of one C source, or why it failed: an attribute Clang does not
// know is an error too, and so is a `-w` that would hide it.
absl::StatusOr<std::unique_ptr<clang::ASTUnit>> ParseUnit(
    std::string_view code, const std::vector<std::string> &arguments,
    std::string_view file_name);

struct SourceFile {
  std::string name;
  std::string code;
};

// KernelRows of sources parsed as GNU C, with the kernel named `k` (a test).
absl::StatusOr<std::vector<std::string>> RowsOfSources(
    std::span<const SourceFile> files, const SliceOptions &options);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_ANALYSIS_H_
