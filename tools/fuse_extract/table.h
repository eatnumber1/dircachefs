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

// The lines only `expected` has as `- LINE` and those only `actual` has as
// `+ LINE`, in sorted order; empty when the tables are the same.
std::string DiffTable(std::string_view expected, std::string_view actual);

// What a test fails with when the tables differ: the diff and the command
// that regenerates the checked-in file.
std::string TableMismatch(std::string_view expected, std::string_view actual,
                          std::string_view regenerate);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_TABLE_H_
