// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The opcodes the kernel's own protocol header declares, and what the rows of
// the kernel say of each, so that an opcode a kernel adds is a new line of the
// table whether or not any row names it.
#ifndef TOOLS_FUSE_EXTRACT_OPCODES_H_
#define TOOLS_FUSE_EXTRACT_OPCODES_H_

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "clang/AST/ASTContext.h"

namespace dcfs {

// One enumerator of `enum fuse_opcode`.
struct Opcode {
  std::string name;
  int64_t value = 0;
};

// The enumerators of `enum fuse_opcode` in the units, ordered by value and
// then by name, from the definition every unit that has one agrees on (the
// kernel's include/uapi/linux/fuse.h, as its compile commands find it). Fails,
// naming `kernel`, when no unit defines the enum (C has no empty enum), when
// two units differ, or when a value is outside 0 to 9999999999 (a row's
// field). Nothing is dropped: two enumerators of one value, CUSE_INIT and the
// byte-swapped INIT values are kept.
absl::StatusOr<std::vector<Opcode>> DeclaredOpcodes(
    std::string_view kernel, std::span<clang::ASTContext *const> units);

// One row per declared opcode, from all of the kernel's other rows:
//   KERNEL op VALUE NAME | derived=D refused=R hand-built=H | STATUS
// D, R and H count the derived, refused and hand-built rows that name the
// value in `op=`; STATUS comes from them alone. Fails, naming the row, when
// one names a value the enum does not declare. The grammar and what each
// status says are in table.txt's header.
absl::StatusOr<std::vector<std::string>> OpRows(
    std::string_view kernel, std::span<const Opcode> declared,
    std::span<const std::string> rows);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_OPCODES_H_
