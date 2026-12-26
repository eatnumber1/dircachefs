#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Prints the combined lcov report of `bazel coverage` (REPORT) cut to our
# code: the records of bedrock/, dcfs/, fusewire/, bench/, examples/, tools/,
# and nothing that measured no line (test files and scripts Bazel lists with
# LF:0). It is the filter of .github/ci/coverage.sh, in a script of its own.
set -euo pipefail
report="${1:?usage: filter_lcov.sh REPORT}"
awk -v RS='end_of_record\n' -v ORS='' '
	/(^|\n)SF:(bedrock|dcfs|fusewire|bench|examples|tools)\// && !/\nLF:0\n/ {
		print $0 "end_of_record\n"
	}
' "$report"
