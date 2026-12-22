// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/opcodes.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "clang/AST/ASTContext.h"

namespace dcfs {

absl::StatusOr<std::vector<Opcode>> DeclaredOpcodes(
    std::string_view, std::span<clang::ASTContext *const>) {
  return absl::UnimplementedError("not yet");
}

absl::StatusOr<std::vector<std::string>> OpRows(std::string_view,
                                                 std::span<const Opcode>,
                                                 std::span<const std::string>) {
  return absl::UnimplementedError("not yet");
}

}  // namespace dcfs
