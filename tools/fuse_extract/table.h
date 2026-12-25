// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The checked-in table of what each request carries, and what a test says
// when the kernels' own source no longer gives it.
#ifndef TOOLS_FUSE_EXTRACT_TABLE_H_
#define TOOLS_FUSE_EXTRACT_TABLE_H_

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// The checked-in files the rows of the kernels make: the table (the derived
// rows, the consumers of a request's arguments, the compat stage's minors and
// the rules of a reply), the refusals (every row that says a send, a function
// or an object is not derived), and the conditions on what the daemon wrote
// that are not shown to refuse anything (replies.h, kAskedRow).
enum class RowKind { kTable, kRefusal, kCondition };

// The file `line` belongs to. A compat stage that is not derived is a fact
// about the table, not a refusal of a send, and stays in the table, as does
// a hand-built request whose opcode is not derived (a consumer must see
// every hand-built request in the table).
RowKind KindOf(std::string_view line);

// The text of a condition's row.
inline constexpr std::string_view kAskedRow = " asks `";

// The text of a hand-built request's row (survey.h, HandBuiltRows).
inline constexpr std::string_view kHandBuiltRow =
    " not modelled: hand-built request";

// What a derived row has in the place of ` | op=` when the object it is of was
// sent before a request was made of it: `opcode=0[never stored]`, or
// `opcode=any[STRUCT.FIELD]`, the bytes of that field.
inline constexpr std::string_view kUnfilledRow = " | opcode=";

// The `op=N[TEXT]` field of a row.
struct OpField {
  int64_t value = 0;
  std::string text;  // `N[TEXT]`
};

// The field a row's ` | op=` starts: the first one outside backticks (a
// refusal quotes C source before its real field), up to the next ` | `.
// nullopt when the row has none; an error naming the row when the field is
// there and N is not a number.
absl::StatusOr<std::optional<OpField>> OpFieldOf(std::string_view row);

// The row of the table that says which opcodes of `kernel` the derived rows
// do not give whole, from all of that kernel's rows:
//   KERNEL incomplete opcodes: N[TEXT] N[TEXT] | rows naming no opcode: C
// the opcodes (in numeric order, or `-`) of every refusal and every
// hand-built request (kHandBuiltRow) whose `op=` names one, and the number
// of such rows that name none, each of which may be a send of any opcode, as
// may a row of an unfilled object (kUnfilledRow), which is counted too.
// Fails as OpFieldOf does.
absl::StatusOr<std::string> IncompleteRow(std::string_view kernel,
                                          std::span<const std::string> rows);

// The file of `kind`: the comment lines of `old_file` (its header, edited by
// hand), then the rows of that kind from `row_texts`, sorted bytewise.
std::string BuildFile(std::string_view old_file,
                      const std::vector<std::string> &row_texts, RowKind kind);

// A rebuilt file, and what a person regenerating should be told of it.
struct Rebuilt {
  std::string file;
  std::string report;
};

// BuildFile, and for the table what its op rows change against `old_file`
// (op_compare.h, OpChanges); the report is empty for the refusals.
Rebuilt Rebuild(std::string_view old_file,
                const std::vector<std::string> &row_texts, RowKind kind);

// The lines only `expected` has as `- LINE` and those only `actual` has as
// `+ LINE`, in sorted order; empty when the tables are the same.
std::string DiffTable(std::string_view expected, std::string_view actual);

// What a test fails with when the tables differ: the diff and the command
// that regenerates the checked-in file.
std::string TableMismatch(std::string_view expected, std::string_view actual,
                          std::string_view regenerate);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_TABLE_H_
