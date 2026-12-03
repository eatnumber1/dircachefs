# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Every tracked C and C++ file is formatted (plan step 7.6a).

The check runs over the real source tree (found through MODULE.bazel's
symlink, as repo_shape_test does), so it sees the files `bazel run
//tools:format` sees. The test is tagged `external`: it is never served from
the test cache.
"""

import os
import subprocess
import sys
import tempfile
import unittest

import format

ROOT = {}


class FormatTest(unittest.TestCase):

    def test_every_tracked_c_and_cxx_file_is_formatted(self):
        files = format.tracked_files(ROOT["root"])
        self.assertTrue(files)
        rc, bad, diagnostics = format.check(
            ROOT["clang_format"], ROOT["style"], ROOT["root"], files)
        self.assertEqual(
            [], bad,
            f"{len(bad)} of {len(files)} files need formatting; "
            "run bazel run //tools:format")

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
            ROOT["root"] = os.path.dirname(
                os.path.realpath(arg[len("anchor="):]))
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
