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
// naming `kernel`, when no unit defines the enum, when two units define it
// differently, when it has no enumerator, or when a value is outside 0 to
// 9999 (the rows are sorted bytewise on a four-digit value). Two enumerators
// of one value are both kept (OpRows says so), and so is every other one,
// CUSE_INIT included: nothing is dropped.
absl::StatusOr<std::vector<Opcode>> DeclaredOpcodes(
    std::string_view kernel, std::span<clang::ASTContext *const> units);

// One row per declared opcode, from all of the kernel's other rows:
//   KERNEL op VALUE NAME | derived=D refused=R hand-built=H | STATUS
// D, R and H count the rows that name the value in `op=`: derived rows,
// refusals (table.h, KindOf) and hand-built requests. STATUS is `derived
// only` (R and H are 0), `derived and others` (D and R + H above 0), `none
// derived` (D is 0, R + H above 0) or `no sender identified` (all three 0: no
// row names the value, which does not say the kernel never sends it, for a
// row that names no opcode may send it). An opcode that shares its value with
// another ends with ` | same value as NAME`, and its counts are the value's.
// Fails, naming the row, when a derived row, a refusal or a hand-built
// request names a value the enum does not declare.
absl::StatusOr<std::vector<std::string>> OpRows(
    std::string_view kernel, std::span<const Opcode> declared,
    std::span<const std::string> rows);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_OPCODES_H_
