# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Every tracked C and C++ file is formatted (plan step 7.6a).

The check runs over the C and C++ files Bazel declares as its data
(//tools:all_cpp_files, in the CPP_FILES environment variable) and not over
the real checkout, so it is cached and runs on a remote executor.
//tools:tree_files_test says the declared files are the ones git tracks, so
the files are the ones `bazel run //tools:format` sees. argv:
`anchor=<the root's BUILD.bazel>`, `clang_format=` and `style=`, then
unittest's.
"""

import os
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import format

ROOT = {}


def declared_cpp_files():
    """The C and C++ files of the tree, as Bazel declared them."""
    return [path[2:] if path.startswith("./") else path
            for path in os.environ["CPP_FILES"].split()]


class FormatTest(unittest.TestCase):

    def test_every_tracked_c_and_cxx_file_is_formatted(self):
        files = format.tracked_files(ROOT["root"], declared_cpp_files())
        self.assertTrue(files)
        rc, bad, diagnostics = format.check(
            ROOT["clang_format"], ROOT["style"], ROOT["root"], files)
        self.assertEqual(
            [], bad,
            f"{len(bad)} of {len(files)} files need formatting; "
            "run bazel run //tools:format; see "
            "docs/rules/style/formatting-enforced.md")

    def test_the_check_fails_on_the_known_bad_fixture(self):
        rc, bad, diagnostics = format.check(
            ROOT["clang_format"], ROOT["style"], ROOT["root"],
            [format.FIXTURE])
        self.assertEqual(1, rc, diagnostics)
        self.assertEqual([format.FIXTURE], bad)


UNFORMATTED = "int main( void ){return 0;}\n"


class CarriedCopiesTest(unittest.TestCase):
    """Step 25.63: tools/carried_copies.txt, docs/style.md
    rule-carried-third-party."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        # No background maintenance or gc in the checkout: it could outlive
        # the test and race its cleanup.
        patcher = mock.patch.dict(os.environ, {
            "GIT_CONFIG_COUNT": "2", "GIT_CONFIG_KEY_0": "maintenance.auto",
            "GIT_CONFIG_VALUE_0": "false", "GIT_CONFIG_KEY_1": "gc.auto",
            "GIT_CONFIG_VALUE_1": "0"})
        patcher.start()
        self.addCleanup(patcher.stop)

    def tearDown(self):
        self.dir.cleanup()

    def checkout(self, rows, paths):
        """A git tree whose manifest has `rows` and whose tracked files are
        `paths`, each holding the unformatted source; returns the formatter's
        file list."""
        manifest = ("# path | status | upstream | pin | sha256\n" +
                    "".join(row + "\n" for row in rows))
        for path, text in [("tools/carried_copies.txt", manifest)] + [
                (path, UNFORMATTED) for path in paths]:
            full = os.path.join(self.root, path)
            os.makedirs(os.path.dirname(full), exist_ok=True)
            with open(full, "w", encoding="utf-8") as f:
                f.write(text)
        subprocess.run(["git", "init", "-q"], cwd=self.root, check=True)
        subprocess.run(["git", "add", "-A"], cwd=self.root, check=True)
        return format.tracked_files(self.root)

    def test_the_checkout_runs_no_background_git_work(self):
        self.checkout([], [])
        for key, value in (("maintenance.auto", "false"), ("gc.auto", "0")):
            done = subprocess.run(
                ["git", "config", "--get", key], cwd=self.root,
                capture_output=True, text=True, check=True)
            self.assertEqual(value, done.stdout.strip())

    def test_an_unmodified_copy_is_not_formatted(self):
        files = self.checkout(
            ["tools/up.c | unmodified | x | y | " + "0" * 64], ["tools/up.c"])
        self.assertEqual([], files)

    def test_a_modified_copy_with_a_style_violation_fails_the_check(self):
        path = "third_party/x/copy.c"
        files = self.checkout(
            [path + " | modified | x | y | " + "0" * 64], [path])
        self.assertEqual([path], files)
        rc, bad, diagnostics = format.check(
            ROOT["clang_format"], ROOT["style"], self.root, files)
        self.assertEqual(1, rc, diagnostics)
        self.assertEqual([path], bad)

    def test_a_c_file_of_ours_under_third_party_is_formatted(self):
        path = "third_party/x/shim.c"
        files = self.checkout([path + " | ours | - | - | -"], [path])
        self.assertEqual([path], files)


def main():
    rest = []
    for arg in sys.argv[1:]:
        if arg.startswith("anchor="):
            # Not realpath: a local run's runfiles are links into the
            # checkout, and the declared files are beside the anchor.
            ROOT["root"] = os.path.dirname(
                os.path.abspath(arg[len("anchor="):]))
        elif arg.startswith("clang_format="):
            ROOT["clang_format"] = os.path.abspath(
                arg[len("clang_format="):])
        elif arg.startswith("style="):
            ROOT["style"] = os.path.abspath(arg[len("style="):])
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
