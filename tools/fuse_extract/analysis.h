// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The shapes of the requests the kernel's fs/fuse client sends, read from its
// own source: what `struct fuse_args` holds when a request is handed to the
// funnel. The analysis is made for this one object and sound by construction:
// it follows one named local `struct fuse_args` over Clang's CFG (not the
// Static Analyzer), and whatever it cannot attribute makes a field Top.
//
// Read the design first: docs/plan/notes/
// kernel-as-fuse-specification-2026-12-21.md, section "The sound extractor";
// it numbers the soundness obligations O1 to O6 that the comments below cite.
#ifndef TOOLS_FUSE_EXTRACT_ANALYSIS_H_
#define TOOLS_FUSE_EXTRACT_ANALYSIS_H_

#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "clang/AST/ASTContext.h"
#include "clang/Frontend/ASTUnit.h"

namespace dcfs {

// Names chosen by the build and not found in the source: the helpers whose
// effect on the object is computed (O2) and the readers of a request's
// arguments that a transport stage models (O6).
struct SliceOptions {
  std::set<std::string> summarised_helpers;
  std::set<std::string> modelled_consumers;
};

// What one translation unit says about the funnel (O3): the functions that
// store a request's `args` member, and for each function with a
// `struct fuse_args *` parameter the callees that get it and whether the
// function writes through it.
struct FunnelEvidence {
  struct Member {
    std::string name;
    std::set<std::string> forwards;
    bool writes = false;
  };
  std::set<std::string> seeds;
  std::vector<Member> members;
  std::vector<std::string> violations;
};

// The funnels of the union of the units' evidence: the seeds and, to a
// fixpoint, every function that hands its parameter unchanged to one.
struct Funnels {
  std::set<std::string> names;
  std::set<std::string> writing;
  std::set<std::string> forwarded_to;
};
Funnels ComputeFunnels(const std::vector<FunnelEvidence> &evidence);

absl::StatusOr<FunnelEvidence> CollectFunnelEvidence(
    clang::ASTContext &context, std::string_view root);

// One line of the table before the kernel label, with the opcode it is about
// (-1 when none is known) and whether it derives a shape.
struct FoundRow {
  std::string text;
  int64_t opcode = -1;
  bool derived = false;
};

struct UnitFindings {
  std::vector<FoundRow> rows;
  std::set<int64_t> compat_opcodes;
  std::set<std::string> writers;
};

absl::StatusOr<UnitFindings> AnalyzeUnit(clang::ASTContext &context,
                                         std::string_view root,
                                         const Funnels &funnels,
                                         const SliceOptions &options);

// The lines of the table for one kernel, sorted, from every unit's findings.
std::vector<std::string> KernelRows(std::string_view kernel,
                                    const std::vector<UnitFindings> &units,
                                    const Funnels &funnels);

// The parse of one source, for a driver or a test.
absl::StatusOr<std::unique_ptr<clang::ASTUnit>> ParseUnit(
    std::string_view code, const std::vector<std::string> &arguments,
    std::string_view file_name);

// The whole of it for one source that holds the funnel too (a test).
absl::StatusOr<std::vector<std::string>> RowsOfSource(
    std::string_view code, const SliceOptions &options);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_ANALYSIS_H_
