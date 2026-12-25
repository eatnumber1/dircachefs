/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#ifndef TOOLS_BASE_TESTUTIL_H_
#define TOOLS_BASE_TESTUTIL_H_

#ifdef __cplusplus
extern "C" {
#endif

int watch_pid(const char *pid_str, int *gone);
int cmd_waitexit(char *const pids[], int count);
#ifndef __cplusplus
/* C only: //test/qemu:waitexit_test declares them for itself. */
int cmd_waitcount(char *const args[], int count);
int cmd_count(char *const args[], int count);
int cmd_waithandles(char *const args[], int count);
int cmd_barrier(char *const args[], int count);
int cmd_waitheld(char *const args[], int count);
#endif

#ifdef __cplusplus
}
#endif

#endif  // TOOLS_BASE_TESTUTIL_H_
