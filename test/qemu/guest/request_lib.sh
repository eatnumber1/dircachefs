# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# shellcheck shell=sh
# Step 26.4b: FUSE requests per user-level operation, from the testonly
# checking daemon's cost counter (dcfs/testonly/cost_counter.h: it replaces
# $DCFS_COUNTERS_FILE after every request, "request.<OPCODE> <n>" lines),
# budgeted like the syscall budgets (guest/request_budgets.txt, compared by
# strace_lib.sh's strace_budget_compare). Sourced by guest/request_counts.sh
# and by //test/qemu:request_lib_test.

# The opcodes counted and budgeted.
REQUEST_KINDS="LOOKUP GETATTR READDIRPLUS READDIR OPENDIR OPEN"

# request_delta BEFORE AFTER: one "OPCODE N" line per REQUEST_KINDS, N the
# requests of that opcode between the two snapshots; fails if a snapshot lacks
# one of them (the daemon writes a line for each opcode from the start).
request_delta() {
	for rd_kind in $REQUEST_KINDS; do
		rd_from=$(testutil count "$1" "request.$rd_kind") || return 1
		rd_to=$(testutil count "$2" "request.$rd_kind") || return 1
		echo "$rd_kind $((rd_to - rd_from))"
	done
}
