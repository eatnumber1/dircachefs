#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Self-check of //tools:toolchain_hermetic_test (step 26.1 rule): the checker
# must pass a probe of the pinned toolchain and fail each of the host's
# leaks: a host include directory, a host C library file, a library loaded
# by the compiler from the host or from anywhere but glibc's directories and
# the repository's lib/ (/nix/store, /app), and a configuration file of the
# host's; and a tool the probe ran without a zero exit or without a record. The
# fixtures are in tools/toolchain_fixtures/ (probe_*.txt).
set -euo pipefail

# $1 the checker, $2 the fixtures' directory, the rest the tools the fixtures
# record (a short list: the probe's real one is in tools/toolchain_probe.bzl).
main() {
  local check=$1 dir=$2 bad out
  shift 2
  # The filter drops the wrapper's shell and coreutils of a recorded LD_DEBUG
  # sample and keeps every other process, the image's /usr/bin/ld.lld too.
  "${check}" --filter <"${dir}/ld_debug_sample.txt" |
    diff - "${dir}/ld_debug_expected.txt" ||
    { echo "FAIL: the filter's output differs from the expected" >&2
      return 1; }
  "${check}" "${dir}/probe_good.txt" "$@" ||
    { echo "FAIL: the good probe was rejected" >&2; return 1; }
  for bad in include files loaded loaded_nix loaded_app \
    loaded_lookalike loaded_relative linker_host config \
    tool_missing tool_rc tool_unrecorded; do
    if out=$("${check}" "${dir}/probe_bad_${bad}.txt" "$@" 2>&1); then
      echo "FAIL: probe_bad_${bad}.txt was accepted" >&2
      return 1
    fi
    grep -q 'FAIL:' <<<"${out}" ||
      { echo "FAIL: probe_bad_${bad}.txt: no reason given" >&2; return 1; }
  done
}

main "$@"
