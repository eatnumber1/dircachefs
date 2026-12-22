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
// the integers its tests of the connection's `minor` compare it with, when
// every store it makes to a struct fuse_args's field, and every call it
// hands one to, is inside the then-branch of such a test (or of a
// conjunction with one) that no label or outer switch's case enters; or
//   KERNEL FILE:FUNC compat unconditional: `STORE` is not inside ...
// when one is not, so the stage may rewrite a request at any minor; or
//   KERNEL FILE:FUNC compat not derived: WHY
// when `minor` is used in any other way, or the function is not found.
std::vector<std::string> CompatRows(std::string_view kernel,
                                    std::span<clang::ASTContext *const> units,
                                    std::string_view root,
                                    std::string_view stage);

// One row per function (or file-scope variable) of the units that stores a
// request header's opcode itself, for each opcode it stores: a request the
// kernel builds by hand, outside struct fuse_args, which the engine's rows
// do not cover (dev.c's fuse_read_interrupt, fuse_read_single_forget,
// fuse_read_batch_forget):
//   KERNEL FILE:FUNC not modelled: hand-built request | op=N[TEXT]
//   KERNEL FILE:FUNC not modelled: hand-built request | opcode not derived:
//       `EXPR`
// A store is an assignment to the `opcode` field of a struct
// fuse_in_header, or an initialiser of it (designated, positional, nested
// or in a compound literal). One whose value is a struct fuse_args's opcode
// is the funnel's own header (dev.c's fuse_args_to_req), whose requests the
// engine's rows cover. Every opcode a header holds is stored so, or copied
// from another header: bytes written into a header by an untyped copy
// (memcpy from elsewhere) are not seen (design: the inherent list).
std::vector<std::string> HandBuiltRows(
    std::string_view kernel, std::span<clang::ASTContext *const> units,
    std::string_view root);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_SURVEY_H_
