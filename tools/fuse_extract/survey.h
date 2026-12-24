// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Two structural facts about a kernel's fs/fuse that the call-site rows
// (analysis.h) do not carry, and that whoever uses the rows must know: which
// functions read a request's arguments (the transport stage, O8), and which
// protocol minors make the compat stage rewrite a request.
#ifndef TOOLS_FUSE_EXTRACT_SURVEY_H_
#define TOOLS_FUSE_EXTRACT_SURVEY_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "clang/AST/ASTContext.h"

namespace dcfs {

// One row per function of the units that reads `in_args` or `in_numargs` of
// a `struct fuse_args` (a read is any use that is not the target of an
// assignment, an increment or a decrement; a header's function is listed
// once):
//   KERNEL FILE:FUNC consumer modelled: MODEL
//   KERNEL FILE:FUNC consumer not modelled
// `modelled` maps a function's name to the model that covers it
// (`wire:dev`).
std::vector<std::string> ConsumerRows(
    std::string_view kernel, std::span<clang::ASTContext *const> units,
    std::string_view root,
    const absl::btree_map<std::string, std::string> &modelled);

// The one row of the function `stage` (the kernel's fuse_adjust_compat):
//   KERNEL FILE:FUNC compat minor < 4;9;12
// the N of its tests `minor < N`, when every use of a struct fuse_args, a
// pointer to one or a field of one other than a read (a store) is inside
// the then-branch of such a test, or of a conjunction with one, that no
// label or outer switch's case enters; or
//   KERNEL FILE:FUNC compat unconditional: `STORE` is not inside ...
// when one is not, so the stage may rewrite a request at any minor; or
//   KERNEL FILE:FUNC compat not derived: WHY
// when `minor` is used in any other way, or the function is not found.
std::vector<std::string> CompatRows(std::string_view kernel,
                                    std::span<clang::ASTContext *const> units,
                                    std::string_view root,
                                    std::string_view stage);

// The requests the kernel builds by hand, outside struct fuse_args (dev.c's
// fuse_read_interrupt and the forgets), which no engine row covers: per
// declaration and opcode it stores into a struct fuse_in_header's `opcode`
// (an assignment or any initialiser), other than a struct fuse_args's opcode
// (the funnel's header, fuse_args_to_req), one row, the table's (table.h,
// KindOf). Bytes put in a header by an untyped copy are not seen (design: "What
// complete means").

// When what the function copies is derived (hand_built.h), a derived row
// (analysis.h) with the fields its header is given,
//   KERNEL FILE:FUNC#1 derived | via=fuse_copy_one | op=N[TEXT] | in=... |
//       ... | guard=- | header=F,G
// and else, with ` | not derived: WHY` last if it copies something,
//   KERNEL FILE:FUNC not modelled: hand-built request | op=N[TEXT]
// or `| opcode not derived: `EXPR`` for a value that is not a constant, an
// increment, a decrement or the opcode's address taken.
std::vector<std::string> HandBuiltRows(
    std::string_view kernel, std::span<clang::ASTContext *const> units,
    std::string_view root);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_SURVEY_H_
