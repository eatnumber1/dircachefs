#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Step 26.14e: one `bazel test` of the noisy job, reported as findings.
#
#   noisy.sh NAME [--targets=LABEL,LABEL...] [driver or bazel arguments...]
#
# Runs the suite (through the test driver, so its --shard and --sizes work) or
# the
# named targets, with the noisy knob (--test_env=DCFS_NOISY=1: run-qemu.sh
# leaves the quiet-kernel sysctls at the kernel's defaults and gives every
# guest two vCPUs; README.md, "A noisy run") and without the tests that are
# quiet by definition (tag quiet-only). At most two guests run at a time (two
# vCPUs each on a four-core runner). Bazel's build event file is summarized by
# tools/noisy_report.h into the job summary, and the logs of every test that
# failed or was flaky are copied to noisy-report/logs/NAME for upload.
#
# Then tools/noisy_verdicts.cc compares each test's runs (those of
# `--runs_per_test`, which share their inputs) with each other: the verdict
# lines of the logs under Bazel's testlogs must be the same in every run
# (russ, 2026-12-14: the tests should be deterministic, so the cache key is
# always accurate). That fails the job, a flaky test (some runs failed) too.
#
# A test that failed (Bazel's exit status 3) is a finding, not a failed job:
# the exit status is 0 then. Anything else that went wrong (a build failure,
# a bad command line, an interrupted run) is the job's own and is returned.
set -uo pipefail
cd "$(dirname "$0")/../.."
# Every Bazel client goes through the gate (tools/agents/README.md,
# "bazel_gate"; ci_test_driver says why it runs on a CI runner).
BAZEL=(python3 -I tools/agents/bazel_gate.py bazel)

name=$1
shift
targets=""
args=()
for arg in "$@"; do
	case "$arg" in
	--targets=*) targets="${arg#--targets=}" ;;
	*) args+=("$arg") ;;
	esac
done

mkdir -p noisy-report
bep="$PWD/noisy-report/$name.bep.json"
common=(--test_env=DCFS_NOISY=1 --test_tag_filters=-quiet-only
	--local_test_jobs=2 --runs_per_test_detects_flakes "--build_event_json_file=$bep")
# One profile per invocation (ci_test_driver writes DCFS_CI_PROFILE; this job
# calls it more than once).
if [ -n "${DCFS_CI_PROFILE:-}" ]; then
	DCFS_CI_PROFILE="${DCFS_CI_PROFILE%.json.gz}-$name.json.gz"
	export DCFS_CI_PROFILE
fi

status=0
if [ -n "$targets" ]; then
	profile_args=()
	if [ -n "${DCFS_CI_PROFILE:-}" ]; then
		mkdir -p "$(dirname "$DCFS_CI_PROFILE")"
		profile_args=("--profile=$DCFS_CI_PROFILE")
	fi
	# shellcheck disable=SC2086 # the labels are words
	"${BAZEL[@]}" test --keep_going "${profile_args[@]}" "${common[@]}" \
		"${args[@]}" -- ${targets//,/ } || status=$?
else
	python3 -I tools/agents/bazel_gate.py bazel run //tools:ci_test_driver \
		-- "${common[@]}" "${args[@]}" || status=$?
fi

# The logs of the tests above. Read before the `bazel run`s below, which build
# in another configuration than a sanitizer's tests and so repoint the link.
testlogs="$(readlink -f bazel-testlogs)"

# Nothing was tested (a shard with nothing in it): no event file, no report.
if [ -f "$bep" ]; then
	"${BAZEL[@]}" run //tools:noisy_report -- --name="$name" --bep="$bep" \
		--testlogs="$testlogs" \
		--logs_out="$PWD/noisy-report/logs/$name" >>"${GITHUB_STEP_SUMMARY:-/dev/stdout}" ||
		status=$?
fi

# The same tests, the same inputs, other verdicts: the test is timer-reliant or
# races, and its cache key does not say what it will do. Split it into a test
# per interleaving (test/qemu/README.md, "A noisy run").
differ=0
# Only an invocation that ran its tests more than once has runs to compare.
# It reads every run_* directory under bazel-testlogs, not only this
# invocation's: CI starts from a fresh output base, but a local run in a
# reused checkout also compares the runs an earlier --runs_per_test left.
if [ -f "$bep" ] && [[ " ${args[*]} " == *" --runs_per_test="* ]]; then
	"${BAZEL[@]}" run //tools:noisy_verdicts -- --testlogs="$testlogs" ||
		differ=1
fi

case "$status" in
0 | 3) exit "$differ" ;;
*) exit "$status" ;;
esac
