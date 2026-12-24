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


class CheckoutCase(unittest.TestCase):
    """A git tree of its own for each test."""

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


class CarriedCopiesTest(CheckoutCase):
    """Step 25.63: tools/carried_copies.txt, docs/style.md
    rule-carried-third-party."""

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


class ChangedFilesTest(CheckoutCase):
    """The files a plain run formats: what differs from the main commit the
    branch began at, since every commit of main is formatted
    (//tools:format_test, in the history gate)."""

    def git(self, *args):
        return subprocess.run(
            ["git", "-c", "user.name=t", "-c", "user.email=t@t", *args],
            cwd=self.root, capture_output=True, text=True,
            check=True).stdout.strip()

    def put(self, path, text=UNFORMATTED):
        full = os.path.join(self.root, path)
        os.makedirs(os.path.dirname(full) or ".", exist_ok=True)
        with open(full, "w", encoding="utf-8") as f:
            f.write(text)

    def lane(self):
        """A lane on a branch of a main that has dcfs/a.cc, b.cc and c.cc."""
        self.checkout([], ["dcfs/a.cc", "dcfs/b.cc", "dcfs/c.cc"])
        self.git("commit", "-q", "-m", "main")
        self.git("update-ref", "refs/remotes/origin/main", "HEAD")

    def test_a_run_takes_the_files_of_the_branch_and_the_tree_alone(self):
        self.lane()
        self.assertEqual([], format.changed_files(self.root))
        self.put("dcfs/a.cc", "int a;\n")
        self.git("commit", "-q", "-am", "committed on the branch")
        self.put("dcfs/b.cc", "int b;\n")
        self.put("dcfs/new.h")
        self.git("add", "dcfs/new.h")
        self.git("rm", "-q", "dcfs/c.cc")
        self.put("dcfs/not_added_yet.cc")
        self.put(".gitignore", "ignored.cc\n")
        self.put("dcfs/ignored.cc")
        self.put("docs/x.md", "x\n")
        self.git("add", "docs/x.md")
        self.assertEqual(["dcfs/a.cc", "dcfs/b.cc", "dcfs/new.h",
                          "dcfs/not_added_yet.cc"],
                         format.changed_files(self.root))

    def test_what_main_got_since_is_not_the_branchs(self):
        self.lane()
        start = self.git("rev-parse", "HEAD")
        self.put("dcfs/b.cc", "int main_only;\n")
        self.git("commit", "-q", "-am", "main goes on")
        self.git("update-ref", "refs/remotes/origin/main", "HEAD")
        self.git("reset", "-q", "--hard", start)
        self.put("dcfs/a.cc", "int a;\n")
        self.assertEqual(["dcfs/a.cc"], format.changed_files(self.root))

    def test_a_lane_that_has_not_fetched_main_lately_does_so_first(self):
        # The lanes' origin is a checkout on the same disk, and nothing else
        # refreshes their origin/main: with an old one, a style that main
        # changed since looks like the branch's own change.
        self.lane()
        with tempfile.TemporaryDirectory() as lane:
            self.git("branch", "-q", "-M", "main")
            subprocess.run(["git", "clone", "-q", self.root, lane], check=True)
            self.put(".clang-format", "x\n")
            self.git("add", ".clang-format")
            self.git("commit", "-q", "-m", "main has another style")
            subprocess.run(["git", "pull", "-q", self.root, "main"], cwd=lane,
                           check=True)
            with open(os.path.join(lane, "dcfs/a.cc"), "w",
                      encoding="utf-8") as f:
                f.write("int a;\n")
            self.assertEqual(["dcfs/a.cc"], format.changed_files(lane))

    def test_another_style_or_clang_format_takes_every_file(self):
        for path in (".clang-format", "MODULE.bazel", "MODULE.bazel.lock",
                     "third_party/llvm/x.BUILD"):
            with self.subTest(path=path):
                self.lane()
                self.put(path, "x\n")
                self.git("add", path)
                self.assertEqual(["dcfs/a.cc", "dcfs/b.cc", "dcfs/c.cc"],
                                 format.changed_files(self.root))
                self.tearDown()
                self.dir = tempfile.TemporaryDirectory()
                self.root = self.dir.name

    def test_a_copy_that_becomes_ours_is_formatted(self):
        # The manifest decides which files are formatted: a changed one may
        # add files that are not themselves changed.
        self.lane()
        self.put("tools/carried_copies.txt", "# changed\n")
        self.assertEqual(["dcfs/a.cc", "dcfs/b.cc", "dcfs/c.cc"],
                         format.changed_files(self.root))

    def test_a_checkout_that_knows_no_main_takes_every_file(self):
        self.checkout([], ["dcfs/a.cc", "dcfs/b.cc"])
        self.git("commit", "-q", "-m", "no main")
        self.assertEqual(["dcfs/a.cc", "dcfs/b.cc"],
                         format.changed_files(self.root))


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
