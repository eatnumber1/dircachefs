# SPDX-License-Identifier: MIT
"""Runs the diff-coverage check (step 25.39a): the gate test's entry point."""

import sys

import diff_coverage_check

if __name__ == "__main__":
    sys.exit(diff_coverage_check.main(sys.argv[1:]))
