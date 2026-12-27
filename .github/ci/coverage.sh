#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# `bazel coverage` for CI (step 7.2): measures our code (.bazelrc, `coverage`
# section) over the tests the arguments select (--config=presubmit, ...), then
# checks that the combined lcov report really has coverage in it (a harness
# that silently stopped shipping profiles must not publish an empty report)
# and copies it to ci-coverage/, which the workflow uploads. Then the gate
# (tools/coverage_gate.h): dcfs/*.cc lines and branches must not be below
# dcfs/coverage_baseline.txt.
set -euo pipefail
# Every Bazel client goes through the gate (tools/agents/README.md,
# "bazel_gate"; ci_test_driver says why it runs on a CI runner).
BAZEL=(python3 -I tools/agents/bazel_gate.py bazel)
targets=(//...)
if [ "${DCFS_CI_KVM:-0}" != 1 ]; then
	targets+=(-//test/qemu:pjdfstest_test_xfs -//test/qemu:pjdfstest_test_btrfs)
fi
# Step 26.16: the JSON trace profile, as in ci_test_driver.
profile_args=()
if [ -n "${DCFS_CI_PROFILE:-}" ]; then
	mkdir -p "$(dirname "$DCFS_CI_PROFILE")"
	# The label and primary output let tools/ci_profile.cc tell a third-party
	# action from ours. The compact execution log (zstd; 0.9 MB for a fast-tier
	# run) shows what each spawn ran and whether it hit the cache.
	profile_args=("--profile=$DCFS_CI_PROFILE" --generate_json_trace_profile
		--experimental_profile_include_target_label
		--experimental_profile_include_primary_output
		"--execution_log_compact_file=${DCFS_CI_PROFILE%.json.gz}.execlog.zst")
fi
# What the job's end runs, built and set aside before the tests: at the end
# the runner is too full to build, and the coverage build shares bazel-bin.
"${BAZEL[@]}" build //tools:coverage_gate_tool //tools:ci_test_driver
tools="$(mktemp -d)"
gate_tool="$tools/coverage_gate_tool"
cp bazel-bin/tools/coverage_gate_tool bazel-bin/tools/ci_test_driver "$tools"
status=0
# Only what the tests need: `//...` also built the style findings and the IR
# reports, which no test of this run reads and presubmit's first shard builds
# (a quarter of the old `fast` job's work in run 51122256060). The report is
# the same without them.
# The runner's default output base, named so that the gate leaves it alone: on
# a developer's machine it gives coverage a base of its own (apart),
# while this job has one configuration and its toolchain restored in this base.
output_base="--output_base=$("${BAZEL[@]}" info output_base)"
"${BAZEL[@]}" "$output_base" coverage --keep_going --build_tests_only "${profile_args[@]}" "$@" \
	-- "${targets[@]}" || status=$?
"$tools/ci_test_driver" --accelerator || true
report="$("${BAZEL[@]}" "$output_base" info output_path)/_coverage/_coverage_report.dat"
mkdir -p ci-coverage
if [ -s "$report" ]; then
	# Our code only (dcfs/, bench/, tools/), and nothing that measured no
	# line (test files and scripts Bazel lists with LF:0).
	.github/ci/filter_lcov.sh "$report" >ci-coverage/coverage.lcov
	# hidden_names.cc is run only by a plain host cc_test
	# (//dcfs:hidden_names_test): hits here prove host tests' profiles reach
	# the report (.bazelrc, `coverage`).
	test/qemu/scripts/check-lcov.sh ci-coverage/coverage.lcov dcfs/hidden_names.cc
	test/qemu/scripts/check-lcov.sh ci-coverage/coverage.lcov dcfs/metadata_cache.cc
	# main.cc runs only in the end-to-end tests: hits here prove the whole
	# guest -> coverage disk -> lcov path, not only the unit tests'.
	test/qemu/scripts/check-lcov.sh ci-coverage/coverage.lcov dcfs/main.cc
	# The gate (step 8.1): dcfs/*.cc lines and branches against the committed
	# baseline; a rise of 0.1 or more adds a note to the job summary. A failure
	# here fails the job, but the report above is already published.
	# Its output also goes to ci-coverage/gate.txt: the badge step (26.28)
	# reads the dcfs line from there.
	"$gate_tool" ci-coverage/coverage.lcov dcfs/coverage_baseline.txt \
		${GITHUB_STEP_SUMMARY:+"$GITHUB_STEP_SUMMARY"} | tee ci-coverage/gate.txt || status=1
else
	echo "coverage.sh: no combined report at $report" >&2
	status=1
fi
if [ "$status" != 0 ]; then
	"$tools/ci_test_driver" --keep-logs=coverage || true
fi
exit "$status"
