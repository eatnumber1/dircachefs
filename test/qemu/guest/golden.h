// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_GOLDEN_H_
#define TEST_QEMU_GUEST_GOLDEN_H_

// The golden of a guest check that depends on the running kernel
// (guest/sync_point.golden): the lines the check expects, one per line, as
// data. Blank lines and lines that start with "#" are left out. A line
//
//     unless PREDICATE: LINE
//
// is LINE unless the kernel satisfies PREDICATE, the name of a function of
// dcfs/backing_filesystem.h that golden.cc names (SyncfsReportsStoppedExt4 is
// the only one, BackingFilesystem::syncfs_fails_when_stopped of ext4): the rule
// of which kernel is in dcfs, not in the golden.

#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// `golden` as the check expects it on the kernel of release `release`
// (uname(2)'s), each line ending in a newline. An error if a line names a
// predicate that is not known or lacks the ": " that ends the name.
absl::StatusOr<std::string> ExpandGolden(std::string_view golden,
                                         std::string_view release);

// The operation whose rows of guest/syscall_budgets.txt bound a check whose
// golden expanded to `expanded`: `op`, or `op` and "-root-fsync" when the
// expansion has the fsync of the source's root, which makes one backing call
// and one sync more.
std::string BudgetOpOfGolden(std::string_view expanded, std::string_view op);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_GOLDEN_H_
