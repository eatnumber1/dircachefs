// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The checked-in table of what each request carries, and what a test says
// when the kernels' own source no longer gives it.
#ifndef TOOLS_FUSE_EXTRACT_TABLE_H_
#define TOOLS_FUSE_EXTRACT_TABLE_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// The two checked-in files the rows of the kernels make: the table (the
// derived rows, the consumers of a request's arguments and the compat stage's
// minors) and the refusals (every row that says a send, a function or an
// object is not derived).
enum class RowKind { kTable, kRefusal };

// The file `line` belongs to. A compat stage that is not derived is a fact
// about the table, not a refusal of a send, and stays in the table, as does
// a hand-built request whose opcode is not derived (a consumer must see
// every hand-built request in the table).
RowKind KindOf(std::string_view line);

// The row of the table that says which opcodes of `kernel` the derived rows
// do not give whole, from all of that kernel's rows:
//   KERNEL incomplete opcodes: N[TEXT] N[TEXT] | rows naming no opcode: C
// the opcodes (in numeric order, or `-`) of every refusal and every
// hand-built request (`not modelled: hand-built request`, survey.h) whose
// `op=` names one, and the number of such rows that name none, each of
// which may be a send of any opcode.
std::string IncompleteRow(std::string_view kernel,
                          std::span<const std::string> rows);

// The file of `kind`: the comment lines of `old_file` (its header, edited by
// hand), then the rows of that kind from `row_texts`, sorted bytewise.
std::string BuildFile(std::string_view old_file,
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
