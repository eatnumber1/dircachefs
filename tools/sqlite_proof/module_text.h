// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_SQLITE_PROOF_MODULE_TEXT_H_
#define TOOLS_SQLITE_PROOF_MODULE_TEXT_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// What crux-llvm 0.12 cannot run of SQLite's C, and what TextForCrux makes of
// it, in order:
//
// 1. An unset part of a value (poison), which crux refuses to touch, is any
//    value (undef); an "align" bundle, which its reader does not know, goes;
//    an empty asm that hands back its operand is that operand. A shift right
//    of one byte may lose bits: the optimizer alone says that it loses none
//    ("exact"), and does it ahead of the check that makes it so (of
//    std::string's size). A wider one may be of a difference of two addresses,
//    where a lost bit is a mistake of the program: it stays.
// 2. SQLITE_TRANSIENT, the address -1, which crux cannot compare with one of a
//    function, is the address of an object that nothing else names.
// 3. A function with "..." that the module defines takes one pointer to its
//    variable arguments instead, laid out as the overflow area of the x86-64
//    va_list, which is where every va_arg of it then looks: crux has no
//    va_start.
// 4. A prefetch, which reads nothing, goes, with the address it alone used: one
//    past the object is an error to crux.
// 5. An order between two addresses asks heap.cc, which answers for null.
// 6. A copy of a length that is a value asks heap.cc, which makes none of no
//    bytes: from null, as an empty std::vector's, it is an error to crux alone.

// The text of an LLVM module (llvm-dis) made one that crux-llvm can run and
// that does the same. An error names a line of a shape this does not know.
absl::StatusOr<std::string> TextForCrux(std::string_view module);

// The index of the bracket that closes the one at `open`, outside of quotes.
absl::StatusOr<size_t> ClosingBracket(std::string_view text, size_t open);

// The parts of `list` between its outermost commas, without blanks around.
absl::StatusOr<std::vector<std::string>> SplitAtCommas(std::string_view list);

// `text` with each function, a vector of its lines from `define` to `}`, as
// `rewrite` leaves it, and every other line as it is.
absl::StatusOr<std::string> RewriteFunctions(
    std::string_view text,
    absl::FunctionRef<absl::Status(std::vector<std::string> &)> rewrite);

// The name, with its `@`, that the first call or parameter list of `line` is
// of: of a `define`, the function.
std::string_view FunctionName(std::string_view line);

}  // namespace dcfs

#endif  // TOOLS_SQLITE_PROOF_MODULE_TEXT_H_
