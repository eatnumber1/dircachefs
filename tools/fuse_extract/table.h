// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The checked-in table of what each request carries, and what a test says
// when the kernels' own source no longer gives it.
#ifndef TOOLS_FUSE_EXTRACT_TABLE_H_
#define TOOLS_FUSE_EXTRACT_TABLE_H_

#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// The table from the rows of each kernel: the comment lines (`#`) of the
// texts in the order given, then the other lines sorted bytewise, one `\n`
// after each. Empty lines are dropped.
std::string MergeTable(const std::vector<std::string> &texts);

// The two checked-in files the rows of the kernels make: the table (the
// derived rows, the consumers of a request's arguments and the compat stage's
// minors) and the refusals (every row that says a send, a function or an
// object is not derived).
enum class RowKind { kTable, kRefusal };

// The file `line` belongs to. A compat stage that is not derived is a fact
// about the table, not a refusal of a send, and stays in the table.
RowKind KindOf(std::string_view line);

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
