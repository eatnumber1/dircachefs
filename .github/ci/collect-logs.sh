#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Copies every test's log, result and guest console (test.outputs/) out of
# bazel-testlogs, a symlink into the output base that actions/upload-artifact
# would not follow, into ./ci-test-logs/<label>. Called by ci_test_driver right
# after a failed `bazel test`, because bazel-testlogs points at the latest
# invocation's configuration only. Bazel leaves the outputs read-only (files
# 0444 in directories 0555), so each file is made with `cat` (our own mode)
# in a directory of ours (step 26.22: `cp --parents` copied the source's mode
# to each directory, and 157 files were lost). POSIX sh and options busybox
# has: the executors' busybox runs this script.
set -eu
label="${1:-all}"
out="$PWD/ci-test-logs/$label"
mkdir -p "$out"
cd "$(readlink -f bazel-testlogs)"
find . \( -name test.log -o -name test.xml -o -name outputs.zip -o -path '*/test.outputs/*' \) -type f -exec sh -c '
	out=$1
	shift
	for file; do
		mkdir -p "$out/$(dirname "$file")"
		cat "$file" >"$out/$file"
	done' sh "$out" {} +
du -sh "$out"
