#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Step 7.1: the C++ toolchain is the pinned clang from toolchains_llvm (self-check:
# toolchain_self_check_test.sh; the version here and in llvm_22.txt move together).
# $1 is tools/cc_toolchain_info.txt: the toolchain's $(CC) and its
# `--version` output.
set -eu
# Row F1523: every command this script runs by name is a link to the declared
# busybox, in the directory of the file $DCFS_HOST_TOOLS names (//test/qemu:
# host_tools); PATH is that directory alone.
: "${DCFS_HOST_TOOLS:?is required}"
PATH=$(cd "${DCFS_HOST_TOOLS%/*}" && pwd)

info=$1
expected_version="22.1.8"

if ! grep -q "^CC=.*llvm_toolchain" "$info"; then
	echo "FAIL: the compiler is not from @llvm_toolchain:" >&2
	cat "$info" >&2
	exit 1
fi
if ! grep -q "clang version $expected_version" "$info"; then
	echo "FAIL: expected clang version $expected_version:" >&2
	cat "$info" >&2
	exit 1
fi
