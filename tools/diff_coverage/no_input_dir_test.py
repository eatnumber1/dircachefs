# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""No tool or workflow writes into the source tree for the diff-coverage
check.

The check used to take its report and its diff from the gitignored directory
tools/diff_coverage/input/ of the tree it checked, through two label flags
and two filegroups. A check that writes into the tree it produces evidence
for leaves it different (and could not run in a session that may not write
there). It is one binary now (diff_coverage_run.py); nothing names the
directory, the flags or the filegroups. The history (docs/plan/, formal/) may.

The tree is found through the real path of MODULE.bazel, like
tools/repo_shape_test.py does (argv: anchor=<MODULE.bazel>).
"""

import os
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = {}

# What names the in-tree inputs: the directory, the filegroups and the label
# flags that pointed at them.
GONE = re.compile(
    r"tools/diff_coverage/input|\binput_lcov\b|\binput_diff\b"
    r"|//tools/diff_coverage:(?:lcov|diff)=|\bno_lcov\b|\bno_diff\b")
# Where the history lives, and what is not ours.
SKIPPED_DIRS = {".git", ".logs", ".review", "lanes", "third_party",
                "node_modules", "plan", "formal"}
# These tests make a fixture tree that has the directory (to show that the
# tool leaves it alone) or hold the pattern itself.
ALLOWED = {"tools/agents/premerge_test.py",
           "tools/diff_coverage/diff_coverage_run_test.py",
           "tools/diff_coverage/no_input_dir_test.py"}


def tree_files(top):
    """The files of the tree below top, as paths relative to it: what git
    tracks or would (not what .gitignore names: a lane's coverage reports and
    logs are megabytes, and reading them made this test run out its 300 s),
    or every file where top is no repository (the fixture below)."""
    if (top / ".git").exists():
        listed = subprocess.run(
            ["git", "ls-files", "-co", "--exclude-standard"], cwd=top,
            capture_output=True, text=True, check=True).stdout.splitlines()
        return sorted(f for f in listed
                      if not SKIPPED_DIRS.intersection(f.split("/")[:-1]))
    found = []
    for directory, names, files in os.walk(top):
        names[:] = sorted(n for n in names if n not in SKIPPED_DIRS
                          and not n.startswith("bazel-"))
        found += [str((pathlib.Path(directory) / name).relative_to(top))
                  for name in sorted(files)]
    return found


def sites(top):
    """[(path below top, line number, line)] of the lines that name what is
    gone, in the text files of the tree except the skipped directories."""
    top = pathlib.Path(top)
    found = []
    for key in tree_files(top):
        path = top / key
        if key in ALLOWED or path.is_symlink():
            continue
        try:
            text = path.read_text(encoding="utf-8")
        except (UnicodeDecodeError, OSError):
            continue
        for number, line in enumerate(text.splitlines(), 1):
            if GONE.search(line):
                found.append((key, number, line.strip()))
    return found


class NoInputDirTest(unittest.TestCase):

    def test_nothing_names_the_in_tree_inputs(self):
        self.assertEqual(sites(ROOT["root"]), [])

    def test_the_scan_sees_each_name_in_a_fixture_tree(self):
        names = ("tools/diff_coverage/input/changes.diff",
                 "--//tools/diff_coverage:lcov=//x", "input_lcov",
                 "//tools/diff_coverage:input_diff", "no_lcov", "no_diff")
        with tempfile.TemporaryDirectory() as tmp:
            top = pathlib.Path(tmp)
            (top / "tools").mkdir()
            for i, name in enumerate(names):
                (top / "tools" / ("f%d.txt" % i)).write_text(
                    "a\n%s\n" % name, encoding="utf-8")
            (top / "docs" / "plan").mkdir(parents=True)
            (top / "docs" / "plan" / "n.md").write_text(
                names[0] + "\n", encoding="utf-8")

            self.assertEqual(
                [(path, number) for path, number, _ in sites(top)],
                [("tools/f%d.txt" % i, 2) for i in range(len(names))])


def main():
    rest = []
    for arg in sys.argv[1:]:
        if arg.startswith("anchor="):
            ROOT["root"] = os.path.dirname(
                os.path.realpath(arg[len("anchor="):]))
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
