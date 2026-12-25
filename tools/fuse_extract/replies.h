// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the kernel holds the daemon's answers to: every condition in fs/fuse on
// what the daemon wrote, and what follows from it (design: "The rules of a
// reply").
#ifndef TOOLS_FUSE_EXTRACT_REPLIES_H_
#define TOOLS_FUSE_EXTRACT_REPLIES_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "clang/AST/ASTContext.h"
#include "tools/fuse_extract/opcodes.h"
#include "tools/fuse_extract/read_functions.h"

namespace dcfs {

// A row for each condition whose sides come to different ends, the Nth of its
// function, and for each function that says whether something holds of what the
// daemon wrote; a row (kAskedRow) for each other condition; and one for each
// rule of `read`, which a person read. table.txt says how they read. `requests`
// and `opcodes` say whose answer a condition is about (askers.h). Fails on a
// struct of the kernel's include/uapi/linux/fuse.h whose name does not say who
// writes it, and that replies.cc does not list.
absl::StatusOr<std::vector<std::string>> ReplyRows(
    std::string_view kernel, std::span<clang::ASTContext *const> units,
    std::string_view root, const ReadFunctions &read,
    std::span<const std::string> requests, std::span<const Opcode> opcodes);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_REPLIES_H_
