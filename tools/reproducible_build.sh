#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Step 26.12 gate: two builds of the shipped outputs, in two copies of the
# repository at different paths and two Bazel output bases, with no disk cache,
# must be byte-identical. Run it with `bazel run //tools:reproducible_build`
# (CI does); it cannot be a `bazel test`, it starts Bazel itself.
#
#   bazel run //tools:reproducible_build [-- <bazel build flags>]
#
# The output is //tools/release:bundle, the files a release publishes: the
# optimized, stripped //dcfs:main (the shipped binary, F1627), //man:dcfs.8,
# the notices, the SBOMs and the sums. It replaces the fastbuild //dcfs:main
# and the page the gate built before; what it no longer compares is the
# unstripped binary (symbols and debug information, which are not published).
# Since step 7.1b the binary builds against a pinned glibc and Linux headers
# (the Debian sysroot of @dcfs_llvm) and the
# compiler runs on pinned libraries; what is left of the host is its glibc,
# which runs clang and lld (their ELF interpreter), so the comparison should
# hold across hosts that run them alike (only the same host has been
# measured). A difference prints the
# strings that differ (tools/repro_compare.py), which is where an embedded
# path, host name or timestamp shows up. The gate's own self-check is
# //tools:repro_compare_self_check_test.
set -euo pipefail

workspace=${BUILD_WORKSPACE_DIRECTORY:?run with: bazel run //tools:reproducible_build}
# Every Bazel client goes through the gate (tools/agents/README.md,
# "bazel_gate"), the checkout's own: the copies below are built from it, and
# their working directories are not where it is (as in the CI test driver).
BAZEL=(python3 -I "$workspace/tools/agents/bazel_gate.py" bazel)
compare="${RUNFILES_DIR:-$0.runfiles}/_main/tools/repro_compare"
# REPRO_TMP=<dir>: keep the copies and outputs there and reuse the outputs of
# an earlier run (for debugging a difference without rebuilding).
if [ -n "${REPRO_TMP:-}" ]; then
	tmp=$REPRO_TMP
	mkdir -p "$tmp"
else
	tmp=$(mktemp -d "${TMPDIR:-/tmp}/dcfs-repro.XXXXXX")
fi
cleanup() {
	for x in a b; do
		if [ -d "$tmp/ob_$x" ]; then
			(cd "$tmp/src_$x" &&
				"${BAZEL[@]}" --output_base="$tmp/ob_$x" shutdown \
					--config=local >/dev/null 2>&1) || true
		fi
	done
	[ -n "${REPRO_TMP:-}" ] && return
	# Bazel makes a directory output, as the bundle, read-only.
	chmod -R u+w "$tmp"/ob_?/execroot/_main/bazel-out/*/bin/tools/release || true
	rm -rf "$tmp"
}
trap cleanup EXIT

targets=(//tools/release:bundle)

for x in a b; do
	[ -d "$tmp/out_$x" ] && continue
	# A copy of the tracked and untracked (not ignored) files, plus the
	# per-checkout bazelrc (it has CI's cache settings): a different path
	# for each build.
	mkdir -p "$tmp/src_$x"
	(cd "$workspace" && git ls-files -co --exclude-standard -z | tar --null -T - -cf -) |
		tar -x -C "$tmp/src_$x"
	[ -f "$workspace/user.bazelrc" ] && cp "$workspace/user.bazelrc" "$tmp/src_$x/"
	(
		cd "$tmp/src_$x"
		# The second build also has a repository contents cache of its own:
		# a path or time that leaked into an extracted repository of the
		# shared cache would then differ between the two (it costs a second
		# extraction of every repository, LLVM's 1.9 GB included).
		contents=()
		if [ "$x" = b ]; then
			contents=(--repo_contents_cache="$tmp/contents_b")
		fi
		# Step 26.16: with DCFS_CI_PROFILE (CI sets it, ending in .json.gz)
		# each build writes its trace profile beside it, as <name>-a and -b.
		profile=()
		if [ -n "${DCFS_CI_PROFILE:-}" ]; then
			mkdir -p "$(dirname "$DCFS_CI_PROFILE")"
			profile=("--profile=${DCFS_CI_PROFILE%.json.gz}-$x.json.gz")
		fi
		# --config=local: a machine whose own rc makes remote the default
		# would otherwise serve both builds from one remote cache, and the
		# comparison would prove nothing.
		"${BAZEL[@]}" --output_base="$tmp/ob_$x" build --config=local \
			--disk_cache= \
			"${contents[@]}" "${profile[@]}" "$@" "${targets[@]}"
		mkdir -p "$tmp/out_$x"
		# The release bundle (tools/release): every file of its directory.
		cp -r --no-preserve=mode bazel-bin/tools/release/bundle "$tmp/out_$x/bundle"
	)
done

args=()
for f in "$tmp/out_a/bundle"/*; do
	args+=("$f" "$tmp/out_b/bundle/${f##*/}")
done
"$compare" "${args[@]}"
echo "reproducible: the release bundle is byte-identical across two builds"
