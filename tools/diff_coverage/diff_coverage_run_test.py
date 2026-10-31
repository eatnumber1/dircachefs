# SPDX-License-Identifier: MIT
"""Tests of diff_coverage_run.py, the one entry point of the diff-coverage
check: `bazel run //tools/diff_coverage:check -- --base=REV`.

The entry point finds the coverage report and computes the diff itself, in
memory, and writes nothing into the tree it checks. Its verdict is the one
the two-input check (diff_coverage_check.py) gives on the same report and the
same `git diff -U0` of the range; that is the table below.
"""

import hashlib
import io
import os
import pathlib
import shutil
import stat
import subprocess
import tempfile
import unittest

import diff_coverage_check
import diff_coverage_run

ROOT = pathlib.Path(__file__).resolve().parents[2]
FILTER_LCOV = ROOT / ".github" / "ci" / "filter_lcov.sh"
# The flags of CI's diff (the entry point's DIFF_COMMAND is the source).
OLD_DIFF = ("git", "-c", "core.quotepath=off", "diff",
            "--diff-algorithm=myers", "-U0", "--no-color", "--no-ext-diff")

# What `bazel coverage` leaves in _coverage_report.dat: our code, and records
# that filter_lcov.sh drops (a file outside dcfs/, bench/ and tools/, and one
# that measured no line).
RAW_REPORT = """TN:
SF:tools/a.cc
DA:1,1
DA:2,%(second)s
BRDA:2,0,0,%(second)s
BRDA:2,0,1,1
LF:2
LH:%(lh)s
BRF:2
BRH:%(brh)s
end_of_record
SF:third_party/x/x.cc
DA:1,1
LF:1
LH:1
end_of_record
SF:tools/script.sh
LF:0
LH:0
end_of_record
"""
COVERED = RAW_REPORT % {"second": 1, "lh": 2, "brh": 2}
UNCOVERED = RAW_REPORT % {"second": 0, "lh": 1, "brh": 1}
EXEMPTIONS = """# Coverage

## Exempt changed lines

| File | Text of the line | Reason |
|---|---|---|
| tools/a.cc | int b; | a fixture reason |
"""
NO_EXEMPTIONS = """# Coverage

## Exempt changed lines

| File | Text of the line | Reason |
|---|---|---|
"""


def snapshot(top):
    """{path: what it is} of everything in the worktree `top`, .git aside."""
    top = pathlib.Path(top)
    seen = {}
    for directory, names, files in os.walk(top):
        names[:] = [n for n in names if n != ".git" or directory != str(top)]
        for name in names + files:
            path = pathlib.Path(directory) / name
            key = str(path.relative_to(top))
            if path.is_symlink():
                seen[key] = ("link", os.readlink(path))
            elif path.is_dir():
                seen[key] = ("dir",)
            else:
                seen[key] = ("file",
                             hashlib.sha256(path.read_bytes()).hexdigest())
    return seen


class RangeCase(unittest.TestCase):
    """A repository with a base commit and one commit on top of it."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name)
        self.repo = self.root / "repo"
        self.repo.mkdir()
        home = str(self.root / "home")
        # git(1), ENVIRONMENT: these replace system/global config, without
        # reading or changing the developer's config.
        self.env = {
            "PATH": os.environ["PATH"], "HOME": home,
            "XDG_CONFIG_HOME": home, "GIT_CONFIG_GLOBAL": os.devnull,
            "GIT_CONFIG_SYSTEM": os.devnull,
            "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@example.com",
            "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@example.com",
        }
        self.git("init", "-q", "-b", "main")
        self.write("README.md", "base\n")
        self.commit("base")
        self.base = self.git("rev-parse", "HEAD").strip()

    def git(self, *args):
        return subprocess.run(
            ["git", "-C", str(self.repo), *args], check=True, env=self.env,
            capture_output=True, text=True).stdout

    def write(self, name, text):
        path = self.repo / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    def commit(self, message):
        self.git("add", "-A")
        self.git("commit", "-q", "-m", message)

    def change(self, names, exemptions=EXEMPTIONS):
        """Commits the C++ file `names` on top of the base, with the script
        and the exemption table the check reads."""
        script = self.repo / ".github" / "ci" / "filter_lcov.sh"
        script.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(FILTER_LCOV, script)
        self.write("docs/coverage.md", exemptions)
        for name in names:
            self.write(name, "int a;\nint b;\n")
        self.commit("work")

    def report(self, text):
        path = self.root / "report.dat"
        path.write_text(text, encoding="utf-8")
        return str(path)

    def environ(self, **extra):
        return {**self.env, "BUILD_WORKSPACE_DIRECTORY": str(self.repo),
                **extra}

    def tool(self, argv, **extra):
        out = io.StringIO()
        status = diff_coverage_run.main(argv, self.environ(**extra), out)
        return status, out.getvalue()

    def two_inputs(self, report):
        """The verdict of the two-input check on the same range: the report
        cut by filter_lcov.sh, and the diff CI makes, in files outside the
        tree."""
        cut = subprocess.run(
            ["bash", str(self.repo / ".github" / "ci" / "filter_lcov.sh"),
             report], check=True, capture_output=True, text=True).stdout
        (self.root / "coverage.lcov").write_text(cut, encoding="utf-8")
        diff = subprocess.run(
            list(OLD_DIFF) + [self.base, "HEAD"], cwd=self.repo,
            env=self.env, check=True, capture_output=True, text=True).stdout
        (self.root / "changes.diff").write_text(diff, encoding="utf-8")
        out = io.StringIO()
        status = diff_coverage_check.main(
            ["--lcov", str(self.root / "coverage.lcov"),
             "--diff", str(self.root / "changes.diff"),
             "--exemptions", str(self.repo / "docs" / "coverage.md")], out)
        return status, out.getvalue()


class VerdictTest(RangeCase):

    CASES = (
        # name, files changed, report, exemptions, exit status
        ("covered", ["tools/a.cc"], COVERED, EXEMPTIONS, 0),
        ("uncovered line", ["tools/a.cc"], UNCOVERED, NO_EXEMPTIONS, 1),
        ("exempted by docs/coverage.md", ["tools/a.cc"], UNCOVERED,
         EXEMPTIONS, 0),
        ("no C++ changed", ["tools/x.py"], UNCOVERED, NO_EXEMPTIONS, 0),
        ("a C++ file with no record", ["tools/b.cc"], COVERED,
         NO_EXEMPTIONS, 1),
    )

    def test_the_verdict_is_the_two_input_checks_on_the_same_range(self):
        for name, files, report, exemptions, expected in self.CASES:
            with self.subTest(case=name):
                self.git("reset", "-q", "--hard", self.base)
                self.git("clean", "-qfdx")
                self.change(files, exemptions)
                path = self.report(report)

                old = self.two_inputs(path)
                self.assertEqual(old[0], expected, old[1])
                new = self.tool(["--base", self.base, "--lcov", path])

                self.assertEqual(new, old)

    def test_an_empty_range_passes(self):
        self.change(["tools/a.cc"])
        status, out = self.tool(["--base", "HEAD", "--lcov",
                                 self.report(UNCOVERED)])

        self.assertEqual(status, 0, out)
        self.assertIn("0 changed lines checked", out)

    def test_a_bad_revision_is_no_verdict(self):
        self.change(["tools/a.cc"])
        status, out = self.tool(["--base", "no-such-rev", "--lcov",
                                 self.report(COVERED)])

        self.assertEqual(status, 2)
        self.assertIn("git diff", out)


class UsageTest(RangeCase):

    def test_no_base_is_no_verdict(self):
        status, _ = self.tool([])

        self.assertEqual(status, 2)

    def test_a_revision_that_is_an_option_is_no_verdict(self):
        self.change(["tools/a.cc"])
        for argv in (["--base=--output=x"], ["--base", "HEAD", "--head=-p"]):
            with self.subTest(argv=argv):
                status, out = self.tool(
                    argv + ["--lcov", self.report(COVERED)])

                self.assertEqual(status, 2)
                self.assertIn("cannot start with -", out)

    def test_a_file_name_git_quotes_is_no_verdict(self):
        self.change(['tools/a"b.cc'])
        status, out = self.tool(
            ["--base", self.base, "--lcov", self.report(COVERED)])

        self.assertEqual(status, 2)
        self.assertIn("git diff: quoted file name", out)

    def test_a_missing_exemption_table_is_no_verdict(self):
        self.change(["tools/a.cc"])
        status, out = self.tool(
            ["--base", self.base, "--lcov", self.report(COVERED),
             "--exemptions", str(self.root / "no-such.md")])

        self.assertEqual(status, 2)
        self.assertIn("no-such.md", out)

    def test_a_report_the_parser_refuses_is_no_verdict(self):
        self.change(["tools/a.cc"])
        status, out = self.tool(
            ["--base", self.base, "--lcov", self.report(
                "SF:tools/a.cc\nDA:one,two\nend_of_record\n")])

        self.assertEqual(status, 2)
        self.assertIn("diff_coverage:", out)

    def test_the_prefix_narrows_the_files_checked(self):
        self.change(["tools/a.cc"], NO_EXEMPTIONS)
        status, out = self.tool(
            ["--base", self.base, "--lcov", self.report(UNCOVERED),
             "--prefix", "dcfs/"])

        self.assertEqual(status, 0, out)
        self.assertIn("0 changed lines checked", out)


class ReportTest(RangeCase):

    def test_a_relative_lcov_is_relative_to_where_bazel_run_was_run(self):
        self.change(["tools/a.cc"], NO_EXEMPTIONS)
        self.report(UNCOVERED)
        status, out = self.tool(
            ["--base", self.base, "--lcov", "report.dat"],
            BUILD_WORKING_DIRECTORY=str(self.root))

        self.assertEqual(status, 1, out)

    def test_without_lcov_the_report_of_the_last_coverage_run_is_read(self):
        self.change(["tools/a.cc"], NO_EXEMPTIONS)
        # bazel-out is a symlink to the output path, which holds _coverage/
        # (bazel info output_path); it is not in git, so no commit has it.
        output = self.root / "output_path"
        (output / "_coverage").mkdir(parents=True)
        (output / "_coverage" / "_coverage_report.dat").write_text(
            UNCOVERED, encoding="utf-8")
        (self.repo / "bazel-out").symlink_to(output)

        status, out = self.tool(["--base", self.base])

        self.assertEqual(status, 1, out)
        self.assertIn("tools/a.cc:2: line has no hit", out)

    def test_without_lcov_and_without_a_report_the_message_says_where(self):
        self.change(["tools/a.cc"])

        status, out = self.tool(["--base", self.base])

        self.assertEqual(status, 2)
        self.assertIn("bazel-out/_coverage/_coverage_report.dat", out)
        self.assertIn("--lcov", out)

    def test_no_workspace_is_no_verdict(self):
        out = io.StringIO()

        self.assertEqual(
            diff_coverage_run.main(["--base", "HEAD"], {"PATH": "/bin"}, out),
            2)
        self.assertIn("BUILD_WORKSPACE_DIRECTORY", out.getvalue())


class SourceTreeTest(RangeCase):

    def test_the_tree_is_byte_identical_ignored_files_included(self):
        self.change(["tools/a.cc"], NO_EXEMPTIONS)
        self.write(".gitignore", "/scratch/\n/bazel-*\n")
        self.commit("ignore")
        self.write("scratch/ignored.txt", "kept\n")
        path = self.report(UNCOVERED)
        before = snapshot(self.repo)

        status, out = self.tool(["--base", self.base, "--lcov", path])

        self.assertEqual(status, 1, out)
        self.assertEqual(snapshot(self.repo), before)
        self.assertFalse(
            (self.repo / "tools" / "diff_coverage" / "input").exists())

    def test_a_read_only_checkout_still_works(self):
        self.change(["tools/a.cc"])
        path = self.report(COVERED)
        before = snapshot(self.repo)
        modes = []
        for directory, names, files in os.walk(self.repo):
            for name in names + files:
                modes.append(pathlib.Path(directory) / name)
        modes.append(self.repo)
        saved = {p: stat.S_IMODE(p.lstat().st_mode) for p in modes
                 if not p.is_symlink()}
        for p in sorted(saved, key=lambda p: -len(p.parts)):
            p.chmod(saved[p] & ~0o222)

        def restore():
            for p in sorted(saved, key=lambda p: len(p.parts)):
                p.chmod(saved[p])

        self.addCleanup(restore)
        # The premise: a write into the checkout is refused. Root writes
        # through a missing permission bit (chmod(2)), so as root this
        # fails here instead of passing without proving anything.
        with self.assertRaises(PermissionError):
            (self.repo / "probe").write_text("x", encoding="utf-8")

        status, out = self.tool(["--base", self.base, "--lcov", path])

        self.assertEqual(status, 0, out)
        self.assertEqual(snapshot(self.repo), before)


if __name__ == "__main__":
    unittest.main()
