#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Prepares a CI runner (a GitHub-hosted ubuntu-24.04 or an `act` job
# container, see third_party/act/README.md) for `bazel test`:
#
#   1. makes /dev/kvm usable if the runner has one (otherwise the tests fall
#      back to TCG, see test/qemu/README.md) and records the result;
#   2. installs the pinned Bazelisk (the repository pins Bazel itself in
#      .bazelversion);
#   3. writes the CI-only settings to user.bazelrc (which .bazelrc imports
#      and .gitignore ignores).
#
# Everything else the build needs is fetched and built by Bazel. What the
# build and the tests still take from the host is listed in README.md under
# "Host requirements" and installed by the workflow before this runs.
set -euo pipefail

SUDO=""
if [ "$(id -u)" != 0 ]; then
	SUDO="sudo"
fi

# --- Free the runner's disk -------------------------------------------------
# Run 40426289656: a cold build alone filled the hosted runner's ~14 GB of free
# disk ("No space left on device" in the test step, before the trim). The
# runner image ships toolchains the build never uses (hermetic: the compiler,
# Python, QEMU and the kernel all come from Bazel); deleting them leaves the
# space to Bazel. GitHub sets RUNNER_ENVIRONMENT=github-hosted on its own
# runners only, so `act` and a developer's machine keep their files. Deleting
# their 22 GB takes a minute or more, so it happens only below 60 GB free: the
# runners had 85 on 2026-12-26, and a presubmit shard used 32.
if [ "${RUNNER_ENVIRONMENT:-}" = "github-hosted" ]; then
	df -h / || true
	if [ "$(df --output=avail -k / | tail -n 1)" -lt $((60 * 1024 * 1024)) ]; then
		$SUDO rm -rf /usr/local/lib/android /usr/share/dotnet /opt/ghc \
			/usr/local/.ghcup /opt/hostedtoolcache/CodeQL
		df -h / || true
	fi
fi

# --- 0. Host tools ----------------------------------------------------------
# What the build and the tests still take from the host (README.md, "Host
# requirements"). GitHub's hosted image has most of it already; `act`'s
# runner image lacked flex, bison, cpio and ninja, which is how they were
# found (Phase 5.2). Packages named here and not in a fresh runner are
# non-hermetic dependencies: make one hermetic, then drop it from this list.
#   cpio             test/qemu/scripts/mkinitramfs.sh packs every initramfs
#   python3          .github/ci/osv.sh (the SBOM generator; Bazel's own
#                    Python is hermetic)
#   coreutils (truncate), curl, xz-utils, git: tests' scratch disks, Bazelisk,
#                    Bazel's archive extraction, repository rules
# Not here any more (step 7.1b): build-essential (the glibc headers and static
# libraries and the Linux UAPI headers are a pinned Debian sysroot of
# @dcfs_llvm; the compiler is the pinned clang, and gcc and ld are never used)
# and libxml2 (@dcfs_llvm ships the shared libraries the pinned LLVM binaries
# need). What the build still takes from the host's C library is its glibc 2.36
# or newer, at run time (ubuntu-24.04 has 2.39; third_party/llvm/README.md).
HOST_PACKAGES="cpio python3 coreutils curl xz-utils git"
export DEBIAN_FRONTEND=noninteractive
if ! dpkg -s $HOST_PACKAGES >/dev/null 2>&1; then
	$SUDO apt-get update -qq
	$SUDO apt-get install -y -qq --no-install-recommends $HOST_PACKAGES
fi

# --- 1. KVM -----------------------------------------------------------------
if [ -e /dev/kvm ]; then
	if [ ! -w /dev/kvm ]; then
		# GitHub's documented recipe for hosted runners; it does nothing
		# useful inside a container (no udev there), hence the chmod below.
		echo 'KERNEL=="kvm", GROUP="kvm", MODE="0666", OPTIONS+="static_node=kvm"' |
			$SUDO tee /etc/udev/rules.d/99-kvm4all.rules >/dev/null || true
		$SUDO udevadm control --reload-rules 2>/dev/null || true
		$SUDO udevadm trigger --name-match=kvm 2>/dev/null || true
	fi
	[ -w /dev/kvm ] || $SUDO chmod a+rw /dev/kvm || true
fi
if [ -w /dev/kvm ]; then
	echo "prepare.sh: /dev/kvm is usable; the tests run under KVM"
	echo "DCFS_CI_KVM=1" >>"$GITHUB_ENV"
else
	echo "prepare.sh: no usable /dev/kvm; the tests run under TCG (slow)"
	echo "DCFS_CI_KVM=0" >>"$GITHUB_ENV"
fi
ls -l /dev/kvm 2>&1 || true

# --- 2. Bazelisk ------------------------------------------------------------
# The pinned release, checked against the sha256 of the pin. The pin is the
# PIN_ lines of tools/agents/bazel_gate.py, the one place that holds it:
# the Bazel wrapper runs only a launcher with that hash, and finds this one
# on PATH. To update, change the version and the hash there together
# (README.md, "CI").
pin() { sed -n "s/^PIN_$1 = \"\(.*\)\"\$/\1/p" tools/agents/bazel_gate.py; }
BAZELISK_VERSION=$(pin VERSION)
BAZELISK_SHA256=$(pin SHA256)
BAZELISK_URL=$(pin URL)
: "${BAZELISK_VERSION:?no BAZELISK_VERSION in tools/agents/bazel_gate.py}"
: "${BAZELISK_SHA256:?no BAZELISK_SHA256 in tools/agents/bazel_gate.py}"
: "${BAZELISK_URL:?no BAZELISK_URL in tools/agents/bazel_gate.py}"
mkdir -p "$HOME/.local/bin"
curl -fsSL -o "$HOME/.local/bin/bazel" \
	"${BAZELISK_URL//\{version\}/$BAZELISK_VERSION}"
echo "$BAZELISK_SHA256  $HOME/.local/bin/bazel" | sha256sum -c -
chmod +x "$HOME/.local/bin/bazel"
echo "$HOME/.local/bin" >>"$GITHUB_PATH"

# --- 3. CI-only Bazel settings ----------------------------------------------
# GitHub's cache quota is 10 GB for every cache of the repository together
# (compressed sizes, `gh api repos/OWNER/REPO/actions/caches`, 2026-12-19):
#   repository cache      3.37 GB
#   extracted LLVM        0.57 GB
#   kernel caches         2 keys x 0.3 GB = 0.6 GB: the plain key (asan and
#                         ubsan have the same: their action keys for the
#                         kernels are equal, measured) and coverage's. 0.3 GB
#                         is measured: the UML kernel's build alone wrote
#                         552 MB to a disk cache (264 MB with zstd -3), the
#                         five QEMU kernels add 41 MB of outputs
#   fixed                 about 4.5 GB, leaving about 5.5 GB for the disk caches

# Which jobs save a disk cache, and how big, is in the budget table at the top
# of tools/ci_disk_cache_test.py (a test fails if one push's artifacts can
# exceed the declared bound). The disk caches are workflow artifacts, not part
# of the cache quota. presubmit's shards save one each (2 GiB of files,
# trimmed), full's 1 GiB each; every other job restores presubmit's first
# shard's read-only.
DISK_CACHE_MAX_GIB=4
# The trim before a save may be tighter than Bazel's own limit above: a job
# whose disk cache is one of many (presubmit's and full's shards) sets
# DCFS_SAVED_DISK_CACHE_GIB, so that the artifacts of one push stay within the
# declared bound (tools/ci_disk_cache_test.py has the budget).
SAVED_DISK_CACHE_GIB=${DCFS_SAVED_DISK_CACHE_GIB:-$DISK_CACHE_MAX_GIB}
echo "DCFS_DISK_CACHE_MAX_BYTES=$((SAVED_DISK_CACHE_GIB * 1024 * 1024 * 1024))" \
	>>"$GITHUB_ENV"
{
	echo "# Written by .github/ci/prepare.sh."
	echo "build --disk_cache=$HOME/.cache/bazel-disk-cache"
	echo "build --repository_cache=$HOME/.cache/bazel-repo-cache"
	# Bazel 9 keeps the extracted repositories (the "repo contents cache")
	# under the repository cache by default ({--repository_cache}/contents,
	# bazel.build/versions/9.2.0/reference/command-line-reference), 37 GB
	# locally, about 12 GB of it the unpacked LLVM. Turn it off (an empty
	# value disables it): with it on, external/<repo> is a symlink into it,
	# and the LLVM save in ci.yml tarred the link, not the tree (354 bytes
	# in run 50621104275). With it off, external/ holds real directories,
	# which ci.yml saves (section 4 below).
	echo "build --repo_contents_cache="
	# The disk cache's limit: one restore holds the archive and the extracted
	# tree on the 14 GB runner at once (2 x 8.30 GB failed in run
	# 40418654162, 2 x 7.15 GB passed; both figures are the compressed
	# archive's size, as actions/cache's "Cache Size" line and the API's
	# `size_in_bytes` give it, and the size of the extracted tree on disk was
	# not measured), and GitHub's repository-wide quota is
	# 10 GB for every cache together. Bazel applies this only while its
	# server idles for 5 minutes, which no job does before it saves, so the
	# workflow's trim step applies the same limit (//tools:trim_disk_cache).
	echo "build --experimental_disk_cache_gc_max_size=${DISK_CACHE_MAX_GIB}G"
	# Logs, not a terminal: one progress line every 30 s, no colors.
	echo "common --color=no --curses=no --show_progress_rate_limit=30"
	if [ -w /dev/kvm ]; then
		:
	else
		# The timeout classes of test/qemu/guest_limits.bzl are measured
		# under KVM; what TCG takes is unmeasured. So every class has the
		# 7200 s every guest test had before the classes (and run-qemu.sh
		# takes the guest's limit from it, less the smaller of 60 s and a
		# quarter): a hang guard here, not a verdict on a slow test. Phase
		# 5.1 measured pjdfstest on ext4 at 3502 s under TCG, 98% of 3600 s.
		echo "test --test_timeout=7200,7200,7200,7200"
	fi
	# Extra settings for a constrained runner (act on a shared machine):
	# ";"-separated lines, e.g. "build --jobs=3;startup --host_jvm_args=-Xmx1g".
	if [ -n "${DCFS_CI_BAZELRC:-}" ]; then
		echo "$DCFS_CI_BAZELRC" | tr ';' '\n'
	fi
} >user.bazelrc
cat user.bazelrc

# --- 4. Where Bazel will put the extracted repositories ----------------------
# Step 26.16b: the workflow caches the output base's external/dcfs_llvm (and
# its marker) across jobs, because Bazel's repo contents cache does not hold
# it (measured: only http_archive repositories become entries there; every
# repository of a rule of ours that runs commands stays in the output base).
# The output base is <user root>/<md5 of the workspace path>, known before
# Bazel starts.
workspace=$(pwd -P)
base="$HOME/.cache/bazel/_bazel_$(id -un)/$(printf %s "$workspace" | md5sum | cut -d' ' -f1)"
echo "DCFS_BAZEL_EXTERNAL=$base/external" >>"$GITHUB_ENV"
