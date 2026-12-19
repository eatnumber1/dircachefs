#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Self-check of the coverage pipeline (step 7.2), on the host (it needs
# neither root nor a kernel): an instrumented program runs, its profile goes
# through scripts/cov-lcov.sh exactly as run-qemu.sh does, and the lcov must
# show the function that ran with hits and the one that did not with none
# (scripts/check-lcov.sh --zero). A report that left out what was not run,
# or an empty one, or a truncated profile taken for good, would fail here.
# PATH is the host-tools directory alone, as in run-qemu.sh.
#
#   coverage_pipeline_test.sh <cov-lcov.sh> <check-lcov.sh> <llvm-profdata>
#       <llvm-cov> <fixture> <fork-fixture>
set -eu

cov_lcov_sh=$1 check=$2 profdata=$3 llvm_cov=$4 fixture=$5 fork_fixture=$6
cov_lcov() { sh "$cov_lcov_sh" "$@"; }

dir="${TEST_TMPDIR:-$(mktemp -d)}/prof"
mkdir -p "$dir"
LLVM_PROFILE_FILE="$dir/%m.profraw" "$fixture" >/dev/null
cov_lcov "$profdata" "$llvm_cov" "$dir" "$dir/out.lcov" "$fixture"
# An llvm-cov that fails (here false(1), which prints nothing) fails the step:
# an empty lcov is not what a failed export leaves behind to be taken for good.
cov_lcov "$profdata" "$(command -v false)" "$dir" "$dir/f.lcov" "$fixture" \
	2>/dev/null && { echo "FAIL: a failing llvm-cov was accepted" >&2; exit 1; }

src=$(sed -n 's|^SF:.*\(test/qemu/testdata/cov_fixture\.cc\)$|\1|p' "$dir/out.lcov" | head -n 1)
if [ -z "$src" ]; then
	echo "FAIL: no cov_fixture.cc in the lcov:" >&2
	cat "$dir/out.lcov" >&2
	exit 1
fi
sh "$check" "$dir/out.lcov" "$src" --zero Uncovered
# And the gate rejects what it should: an empty file, a file without the
# source, and a covered function claimed to be uncovered.
: >"$dir/empty.lcov"
sh "$check" "$dir/empty.lcov" "$src" 2>/dev/null &&
	{ echo "FAIL: an empty lcov was accepted" >&2; exit 1; }
if sh "$check" "$dir/out.lcov" no/such/file.cc 2>/dev/null; then
	echo "FAIL: a missing source was accepted" >&2
	exit 1
fi
if sh "$check" "$dir/out.lcov" "$src" --zero Covered 2>/dev/null; then
	echo "FAIL: a function with hits was accepted as uncovered" >&2
	exit 1
fi

# A profile cut short (a process killed while writing it) must fail the step
# and name the file, not silently drop the coverage of its binary: one good
# and one truncated profile together fail too, and so does a link to nothing
# (the guest's tar can leave one): each is named.
bad="$dir/bad"
mkdir -p "$bad"
cp "$dir"/*.profraw "$bad/good.profraw"
cp "$dir"/*.profraw "$bad/cut.profraw"
ln -s /nonexistent "$bad/gone.profraw"
size=$(wc -c <"$bad/cut.profraw")
truncate -s $((size / 2)) "$bad/cut.profraw"
if cov_lcov "$profdata" "$llvm_cov" "$bad" "$bad/out.lcov" "$fixture" 2>"$bad/err"; then
	echo "FAIL: a truncated profile was accepted" >&2
	exit 1
fi
if ! grep -q cut.profraw "$bad/err" || ! grep -q gone.profraw "$bad/err"; then
	echo "FAIL: the error does not name both bad profiles:" >&2
	cat "$bad/err" >&2
	exit 1
fi

# Step 26.14f: a fork under continuous-mode profiling (the guests' mode: the
# processes share the profile's counters). A function that returns in both
# processes makes llvm-cov derive a negative count; cov-lcov.sh must refuse
# the report and name the line, not hand an artifact on to the gate (a count
# of 4294967295 would pass for a taken branch). `twice` is that shape; so is
# `exec`, a fork inline whose child execs (testutil sync-point), though the
# child never returns. The same jobs with the child's life apart from the
# parent's, through dcfs::ForkSplit (`split`; returns in the child only) and
# a function of its own (`execsplit`; testutil.c fork_exec), give reports
# cov-lcov.sh accepts.
fail() {
	echo "FAIL: $1:" >&2
	cat "$2" >&2
	exit 1
}
fork_report() {
	cov_lcov "$profdata" "$llvm_cov" "$dir/$1" "$dir/$1/out.lcov" \
		"$fork_fixture" 2>"$dir/$1/err"
}
for mode in twice exec split execsplit; do
	want=accepted
	case $mode in twice | exec) want=refused-naming-the-line ;; esac
	got=accepted
	mkdir -p "$dir/$mode"
	LLVM_PROFILE_FILE="$dir/$mode/%m%c.profraw" "$fork_fixture" "$mode"
	fork_report "$mode" || got=refused
	grep -q "cov_fork_fixture.cc:" "$dir/$mode/err" && got=$got-naming-the-line
	[ "$got" = "$want" ] || fail "$mode was $got, not $want" "$dir/$mode/err"
done
# Parent() and Child() each ran once.
for fn in Parent Child; do
	hits=$(sed -n 's/^FNDA:\([0-9]*\),\(.*\)$/\1 \2/p' "$dir/split/out.lcov" | awk -v f="$fn" 'index($2, f) { print $1; exit }')
	[ "${hits:-}" = 1 ] || fail "$fn: ${hits:-no} hits" "$dir/split/out.lcov"
done
