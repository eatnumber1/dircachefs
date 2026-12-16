#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Self-check of //tools:toolchain_test (step 26.1 rule): the checker must pass
# the pinned clang's info file and reject a host gcc and another clang version.
set -eu
# Row F1523: every command this script runs by name is a link to the declared
# busybox, in the directory of the file $DCFS_HOST_TOOLS names (//test/qemu:
# host_tools); PATH is that directory alone.
: "${DCFS_HOST_TOOLS:?is required}"
PATH=$(cd "${DCFS_HOST_TOOLS%/*}" && pwd)

check=$1
dir=$2

"$check" "$dir/llvm_22.txt" || {
	echo "FAIL: the pinned clang's info file was rejected" >&2
	exit 1
}
for bad in gcc llvm_23; do
	if "$check" "$dir/$bad.txt" 2>/dev/null; then
		echo "FAIL: $bad.txt was accepted" >&2
		exit 1
	fi
done
