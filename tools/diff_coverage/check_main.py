# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Runs the diff-coverage check: `bazel run //tools/diff_coverage:check`."""

import sys

import diff_coverage_run

if __name__ == "__main__":
    sys.exit(diff_coverage_run.main(sys.argv[1:]))
