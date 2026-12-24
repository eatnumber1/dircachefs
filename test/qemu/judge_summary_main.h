// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The command `testutil judge-summary` (tools/base/testutil.c): the totals of
// the results files of guest/sqlite_durability.sh's workers, judge_summary.h's
// RunJudgeSummary with the arguments after the command name.
#ifndef DCFS_TEST_QEMU_JUDGE_SUMMARY_MAIN_H_
#define DCFS_TEST_QEMU_JUDGE_SUMMARY_MAIN_H_

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// The exit status of the command; its arguments, each followed by a NUL, are
// the `size` bytes at `args`.
int JudgeSummaryMain(const void *args, size_t size);

#ifdef __cplusplus
}
#endif

#endif  // DCFS_TEST_QEMU_JUDGE_SUMMARY_MAIN_H_
