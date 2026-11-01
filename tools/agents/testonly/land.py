#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The stub of the module under test, for the red commit of land.

It stands in for tools/agents/land.py (the green commit replaces it) at the
one path a first commit may carry it, testonly/ (tools/agents/README.md,
"test_first_tool": the first commit of a slice adds or changes only tests).
It parses the arguments and returns 0, so every test of land_test.py fails
on an assertion, never on an import.
"""

import argparse
import sys


def main(argv, env=None, stdout=sys.stdout, stderr=sys.stderr):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lane", required=True, help="the lane's number")
    parser.add_argument("--branch", required=True, help="the step branch")
    parser.parse_args(argv)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
