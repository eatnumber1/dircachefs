// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Every place where fs/fuse copies bytes out to user memory, and what each
// hands over: the other end of the rows of analysis.h, whose objects are
// followed only to a request (design: "The copy to the daemon").
#ifndef TOOLS_FUSE_EXTRACT_COPIES_H_
#define TOOLS_FUSE_EXTRACT_COPIES_H_

#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "clang/AST/ASTContext.h"
#include "tools/fuse_extract/read_functions.h"

namespace dcfs {

// The arguments that make a kernel's `__user` show in the types Clang gives
// (include/linux/compiler_types.h): CopyRows reads it there.
inline constexpr std::array<std::string_view, 2> kUserTags = {
    "-DCONFIG_DEBUG_INFO_BTF=1", "-DCONFIG_PAHOLE_HAS_BTF_TAG=1"};

// A row for each copy out of a function of fs/fuse that chooses the bytes, and
// for each function whose user memory is not the daemon's: table.txt says how
// they read. `hand_built` holds `FILE:FUNC` of each function whose request is
// derived (HandBuiltRows). Fails when what may be the daemon's memory is given
// to a function that is not in `read`, unless its own body, seen here, only
// reads and gives a value.
absl::StatusOr<std::vector<std::string>> CopyRows(
    std::string_view kernel, std::span<clang::ASTContext *const> units,
    std::string_view root, const absl::btree_set<std::string> &hand_built,
    const ReadFunctions &read);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_COPIES_H_
