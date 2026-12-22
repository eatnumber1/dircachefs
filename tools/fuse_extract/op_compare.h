// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the op rows (opcodes.h) of one kernel add to or take from those of the
// kernel before it in the table, so that a new op stands out in a block whose
// every row starts with a new version.
#ifndef TOOLS_FUSE_EXTRACT_OP_COMPARE_H_
#define TOOLS_FUSE_EXTRACT_OP_COMPARE_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// One row per kernel that has op rows in `texts` (the rows files, or the
// lines of a table), compared with the kernel before it in version order:
//   KERNEL ops compared with PREV | added: NAME(N) | removed: none | renamed:
//   N:OLD>NEW
// each list is the ops (`none`), a value with several names shows them
// joined by `,`. The oldest kernel's row is
//   KERNEL ops compared with -: no predecessor
std::vector<std::string> OpCompareRows(std::span<const std::string> texts);

// What `new_table` has in its op rows against `old_table`'s, for a person
// regenerating, as one block of `op changes, OLD (checked in) to NEW
// (regenerated):` (added, removed, renamed) for each of:
//   the newest kernel of each table, so a kernel replaced by a later one is
//     compared with what it replaces, whether or not its predecessor is
//     still in the new table;
//   every kernel of the new table the old lacks, against the old kernel of
//     its major.minor (the newest of them), else the nearest older one, else
//     the oldest (a pair already printed is not repeated);
// then `kernels dropped from the table:` the old kernels the new lacks.
std::string OpChanges(std::string_view old_table, std::string_view new_table);

}  // namespace dcfs

#endif  // TOOLS_FUSE_EXTRACT_OP_COMPARE_H_
