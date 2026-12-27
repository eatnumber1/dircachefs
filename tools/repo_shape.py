# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""python_parses, the one check of the repository's shape that is not
//tools/repo_shape's: only Python parses Python. It goes with the last .py
file.

`python3 -I tools/repo_shape.py [root]` prints its problems and exits 1 if
there are any.
"""

import argparse
import ast
import os
import sys


def python_parses(root):
    """Each .py file of tools/repo_shape_python_files.txt parses: no test runs
    the scripts of docs/plan/notes."""

    def read(path):
        with open(os.path.join(root, path), encoding="utf-8") as f:
            return f.read()

    problems = []
    for path in read("tools/repo_shape_python_files.txt").split("\n"):
        if not path.endswith(".py") or path.startswith("#"):
            continue
        try:
            ast.parse(read(path))
        except (SyntaxError, ValueError):
            problems.append(
                "%s: does not parse as Python; fix: make it valid Python; "
                "see docs/rules/style/freeze-python.md" % path)
    return problems


def main(argv):
    parser = argparse.ArgumentParser(prog="repo_shape")
    parser.add_argument("root", nargs="?", default=os.path.dirname(
        os.path.dirname(os.path.realpath(__file__))))
    problems = python_parses(parser.parse_args(argv[1:]).root)
    for message in problems:
        print(message)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
