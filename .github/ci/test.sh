#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# `bazel test` for CI: the arguments are Bazel's (--config=fast, ...), every
# target is tested (--keep_going: a failure must not hide the others) and
# with the restored disk cache, an unchanged test is a cached pass (Bazel
# invalidates on any input change, so this is sound); every push still
# builds and tests what changed; a runner that lost KVM still runs the
# changed tests (under TCG, slower).
#
# Without KVM (DCFS_CI_KVM=0, set by prepare.sh) pjdfstest runs on ext4
# only: under TCG it takes about 3500 s per filesystem (Phase 5.1), so all
# three would not fit a job, and xfs and btrfs are still covered by the
# other tests' xfs and btrfs variants.
#
# Sharding (step 7.4b), for the suites too long for one runner:
#   --shard=I/N      test shard I of N (0 <= I < N) of the suite instead of
#                    all of it: the test targets of `bazel query` that
#                    `bazel cquery` does not find incompatible with the
#                    configuration, dealt out by .github/ci/shard.sh, and
#                    passed to `bazel test` as explicit targets (so the result
#                    cache applies per shard). A listing that fails, or is
#                    empty, fails the script: a shard that tested nothing
#                    must not look like one that passed (from 2026-10-23
#                    CI's `full` job listed 0 targets per shard and passed);
#   --list           print the targets this invocation would test, one per
#                    line, and exit (no `bazel test`). On standard error the
#                    shard and sizes are logged (`test.sh: shard I/N of sizes
#                    a,b: K test targets`), then each target of the shard as
#                    `test.sh: listed SIZE LABEL` (also without --list): the
#                    evidence of a large-tier pass (tools/agents/large_tier.py);
#   --sizes=a,b      only tests of these sizes (default: all); the `full`
#                    job's shards take large and enormous, small and medium
#                    having run in `presubmit`.
#   --tag=NAME       only the tests tagged NAME (default: every test except the
#                    ones tagged `xfstests`, which have a job of their own,
#                    step 17.1: sixty-nine shards of minutes each would
#                    double the full, asan and ubsan jobs); --tag also takes
#                    --shard and --sizes;
#   --weekly         test the weekly deferred tests (step 5.13: ASan and UBSan
#                    variants of idle_long_test, pjdfstest and bench_full_test);
#                    none of them in the listing fails the script, like any
#                    empty listing (it used to say "nothing to test", exit 0);
#   --print-queries  print the cquery expression of each size (no Bazel run),
#                    for //tools:test_sh_test.
# These are consumed here; every other argument goes to Bazel.
#
# Every Bazel client goes through the gate, tools/agents/bazel_gate.py
# (tools/agents/README.md, "bazel_gate"): the listing's `bazel query` and
# `bazel cquery` and the `bazel test`, one after the other, with no claim held
# between them. The gate is always on, on a runner too (no variable turns it
# off); its lock directory is made on demand, and it needs no KVM, so CI runs
# the same commands. The path is relative to the repository root, where this
# script runs (./.github/ci/shard.sh below too).
#
# Profile (step 26.16): with DCFS_CI_PROFILE set (the workflow does, one file
# per job and shard), `bazel test` writes its JSON trace profile there
# (gzipped by its .gz suffix) and the compact execution log beside it;
# tools/ci_profile.py sums the profile into the job summary and the workflow
# uploads both.
set -euo pipefail

BAZEL=(python3 -I tools/agents/bazel_gate.py bazel)

shard=""
tag=""
print_queries=0
list=0
sizes="small,medium,large,enormous"
weekly=0
bazel_args=()
config_args=()
for arg in "$@"; do
	case "$arg" in
	--shard=*) shard="${arg#--shard=}" ;;
	--sizes=*) sizes="${arg#--sizes=}" ;;
	--list) list=1 ;;
	--tag=*) tag="${arg#--tag=}" ;;
	--print-queries) print_queries=1 ;;
	--weekly) weekly=1 ;;
	*)
		bazel_args+=("$arg")
		# cquery takes the build options (--config=asan, ...) but not
		# the test options (--test_timeout, ...).
		case "$arg" in --config=* | --define=*) config_args+=("$arg") ;; esac
		;;
	esac
done

is_sanitizer=0
for c in "${config_args[@]}"; do
	case "$c" in
	--config=asan | --config=ubsan) is_sanitizer=1 ;;
	esac
done

# The xfstests shards need KVM: under TCG one takes hours (the generic tests
# are file system work for the guest's own CPU) and a backing file system's six
# would not fit a job. Say so in the log, and test nothing.
case "$tag" in
xfstests*)
	if [ "$list" != 1 ] && [ "$print_queries" != 1 ] && [ "${DCFS_CI_KVM:-0}" != 1 ]; then
		echo "test.sh: no KVM on this runner: the xfstests shards (--tag=$tag) are not run" >&2
		exit 0
	fi
	;;
esac

# In 28 CI runs these sanitizer runs never caught a bug and cost about 150 busy
# minutes per run. Moved out of per-push CI and into the weekly workflow.
sanitizer_weekly_tests=(
	//test/qemu:idle_long_test_uml
	//test/qemu:bench_full_test
	//test/qemu:pjdfstest_chown_test_ext4
	//test/qemu:pjdfstest_chown_test_xfs
	//test/qemu:pjdfstest_chown_test_btrfs
	//test/qemu:pjdfstest_rename_test_ext4
	//test/qemu:pjdfstest_rename_test_xfs
	//test/qemu:pjdfstest_rename_test_btrfs
	//test/qemu:pjdfstest_rename2_test_ext4
	//test/qemu:pjdfstest_rename2_test_xfs
	//test/qemu:pjdfstest_rename2_test_btrfs
	//test/qemu:pjdfstest_rest_test_ext4
	//test/qemu:pjdfstest_rest_test_xfs
	//test/qemu:pjdfstest_rest_test_btrfs
)

excluded=()
if [ "${DCFS_CI_KVM:-0}" != 1 ]; then
	excluded+=(
		//test/qemu:pjdfstest_test_xfs
		//test/qemu:pjdfstest_test_btrfs
		//test/qemu:pjdfstest_chown_test_xfs
		//test/qemu:pjdfstest_chown_test_btrfs
		//test/qemu:pjdfstest_rename_test_xfs
		//test/qemu:pjdfstest_rename_test_btrfs
		//test/qemu:pjdfstest_rename2_test_xfs
		//test/qemu:pjdfstest_rename2_test_btrfs
		//test/qemu:pjdfstest_rest_test_xfs
		//test/qemu:pjdfstest_rest_test_btrfs
	)
fi
if [ "$is_sanitizer" = 1 ] && [ "$weekly" = 0 ]; then
	# In 28 CI runs these sanitizer runs never caught a bug and cost about 150
	# busy minutes per run.
	excluded+=("${sanitizer_weekly_tests[@]}")
fi

# The cquery expression of the tests of size $1 this invocation may run. Tests
# tagged `manual` run only when asked for by name (step 11.2b:
# stress_random_test_*): `bazel test //...` skips them, and so must this. With
# --tag only the tests with that tag; without, none tagged `xfstests` (they
# are the `xfstests` job's, step 17.1).
query() {
	if [ -n "$tag" ]; then
		echo "attr(size, '^$1\$', attr(tags, '$tag', tests(//...))) except attr(tags, 'manual', tests(//...))"
	else
		echo "attr(size, '^$1\$', tests(//...)) except attr(tags, 'manual|xfstests', tests(//...))"
	fi
}

if [ "$print_queries" = 1 ]; then
	for size in ${sizes//,/ }; do query "$size"; done
	exit 0
fi

# The `SIZE LABEL` lines of the tests this shard may run, before sharding.
# `bazel query` lists the set without analysing it, so the `manual` fixture
# //third_party/tlaplus:tlc_classes_test_unknown_fixture, which fails analysis
# by design, is only named and dropped by `except`; cquery of the expression
# would analyse `tests(//...)` and fail. `bazel cquery` of exactly those
# labels drops the ones incompatible with the configuration. Either failing
# fails the listing (no --keep_going: a test whose analysis breaks must not
# drop out). Call this as `x=$(suite_tests)`: a pipeline loses its status.
suite_tests() {
	local size labels
	for size in ${sizes//,/ }; do
		labels=$("${BAZEL[@]}" query "$(query "$size")" \
			--output=label) || return 1
		[ -n "$labels" ] || continue
		# One label per line: query takes any white space between them.
		# --query_file: `bazel help cquery --long` says "query will read the
		# query from the file named here"; a command line holds fewer labels.
		printf 'set(%s)\n' "$labels" >|"$query_file"
		"${BAZEL[@]}" cquery "${config_args[@]}" --query_file="$query_file" \
			--output=starlark \
			--starlark:expr="'' if 'IncompatiblePlatformProvider' in str(providers(target)) else str(target.label)" |
			awk -v size="$size" 'NF { sub(/^@@/, "", $1); print size, $1 }' || return 1
	done
}

# Drops the lines whose label is one of the arguments.
without() {
	awk -v list="$*" 'BEGIN { n = split(list, a, " "); for (i = 1; i <= n; i++) drop[a[i]] = 1 } NF && !($2 in drop)'
}

# Keeps only the lines whose label is one of the arguments.
only() {
	awk -v list="$*" 'BEGIN { n = split(list, a, " "); for (i = 1; i <= n; i++) keep[a[i]] = 1 } $2 in keep'
}

targets=(//...)
if [ -n "$tag" ] && [ -z "$shard" ]; then
	shard=0/1 # a tag selects test targets, which only the shard path lists
fi
if [ "$weekly" = 1 ] && [ -z "$shard" ]; then
	shard=0/1 # weekly selects deferred targets, which only the shard path lists
fi
if [ -n "$shard" ]; then
	query_file=$(mktemp)
	trap 'rm -f "$query_file"' EXIT
	if ! listing=$(suite_tests); then
		echo "test.sh: the listing of the tests failed (sizes $sizes): a failed" \
			"listing is no answer, not an empty one" >&2
		exit 1
	fi
	if [ "$weekly" = 1 ]; then
		listing=$(printf '%s\n' "$listing" | only "${sanitizer_weekly_tests[@]}")
	fi
	listing=$(printf '%s\n' "$listing" | without "${excluded[@]}")
	if [ -z "$listing" ]; then
		echo "test.sh: the listing is empty (sizes $sizes${tag:+, tag $tag}): a run that" \
			"tests nothing is no answer" >&2
		exit 1
	fi
	dealt=$(printf '%s\n' "$listing" | ./.github/ci/shard.sh "${shard%/*}" "${shard#*/}")
	targets=()
	[ -z "$dealt" ] || mapfile -t targets <<<"$dealt"
	echo "test.sh: shard $shard of sizes $sizes: ${#targets[@]} test targets" >&2
	# The evidence of a large-tier pass is this log (tools/agents/large_tier.py):
	# Bazel's summary names neither the tests the run was to test nor their sizes.
	printf '%s\n' "$listing" |
		awk -v list="${targets[*]}" 'BEGIN { n = split(list, a, " "); for (i = 1; i <= n; i++) keep[a[i]] = 1 } $2 in keep { print "test.sh: listed " $1 " " $2 }' >&2
	if [ "${#targets[@]}" = 0 ]; then
		# Only a shard of N dealt out of fewer than N targets: the listing is not
		# empty (above).
		echo "test.sh: nothing to test in this shard" >&2
		exit 0
	fi
else
	for label in "${excluded[@]}"; do targets+=("-$label"); done
fi
if [ "$list" = 1 ]; then
	printf '%s\n' "${targets[@]}"
	exit 0
fi
profile_args=()
if [ -n "${DCFS_CI_PROFILE:-}" ]; then
	mkdir -p "$(dirname "$DCFS_CI_PROFILE")"
	# The label and primary output let tools/ci_profile.py tell a third-party
	# action from ours. The compact execution log (zstd; 0.9 MB for a fast-tier
	# run) shows what each spawn ran and whether it hit the cache.
	profile_args=("--profile=$DCFS_CI_PROFILE" --generate_json_trace_profile
		--experimental_profile_include_target_label
		--experimental_profile_include_primary_output
		"--execution_log_compact_file=${DCFS_CI_PROFILE%.json.gz}.execlog.zst")
fi
status=0
"${BAZEL[@]}" test --keep_going "${profile_args[@]}" "${bazel_args[@]}" \
	-- "${targets[@]}" || status=$?
if [ "$status" != 0 ]; then
	# Keep the logs of this invocation (the next one may use another
	# configuration, and bazel-testlogs only follows the latest).
	./.github/ci/collect-logs.sh "$(echo "${*:-all}" | tr -c 'A-Za-z0-9\n' _)" || true
fi
exit "$status"
