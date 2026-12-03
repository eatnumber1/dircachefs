#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Prints the combined lcov report of `bazel coverage` (REPORT) cut to our
# code: the records of dcfs/, bench/ and tools/ files, and nothing that
# measured no line (test files and scripts Bazel lists with LF:0). It is the
# filter of .github/ci/coverage.sh, in a script of its own so that
# tools/agents/premerge.py, which runs the diff-coverage check on a lane's
# affected tests before a merge (tools/agents/README.md, "The pre-merge
# record"), applies the very same one.
set -euo pipefail
report="${1:?usage: filter_lcov.sh REPORT}"
awk -v RS='end_of_record\n' -v ORS='' '
	/(^|\n)SF:(dcfs|bench|tools)\// && !/\nLF:0\n/ { print $0 "end_of_record\n" }
' "$report"
