# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Checks tracked hooks and their installer with real Git commits."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock


class GitHooksTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="hooks test ")
        self.addCleanup(tmp.cleanup)
        self.repo = Path(tmp.name)
        self.environ = dict(os.environ, GIT_CONFIG_NOSYSTEM="1",
                            GIT_CONFIG_GLOBAL=os.devnull,
                            GIT_AUTHOR_NAME="Test",
                            GIT_AUTHOR_EMAIL="t@example.com",
                            GIT_COMMITTER_NAME="Test",
                            GIT_COMMITTER_EMAIL="t@example.com")
        self.git("init", "-q", check=True)
        source = Path(__file__).absolute().parent
        for path in ("tools/githooks/commit-msg",
                     ".github/ci/commit_subjects.sh", "tools/install_hooks.sh"):
            destination = self.repo / path
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source.parent / path, destination)
        self.git("config", "--local", "core.hooksPath", "tools/githooks")

    def git(self, *args, **kwargs):
        return subprocess.run(
            ["git", *args], cwd=self.repo, env=self.environ,
            text=True, capture_output=True, **kwargs)

    def commit_message(self, message):
        return self.git("commit", "--allow-empty", "-F", "-", input=message)

    def test_accepts_good_message(self):
        message = ("25.140: tools: good message\n\nShort body.\n\n"
                   "Co-Authored-By: N/A\n")
        result = self.commit_message(message)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_rejects_message_without_co_author_trailer(self):
        # docs/style.md, Commit body: every commit names its co-author.
        result = self.commit_message(
            "25.140: tools: no trailer\n\nBody.\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("missing Co-Authored-By trailer", result.stderr)

    def test_accepts_raw_editor_message_with_long_template_comments(self):
        # githooks(5), commit-msg: the hook sees the proposed message file.
        # git-stripspace(1), --strip-comments: remove template comments.
        # docs/style.md, Commit body: this comment exceeds the 72-column limit.
        comment = "# modified: " + "long/path/" * 8
        message = "\n".join((comment, "25.140: tools: editor message", "",
                             "Short body.", "",
                             "Co-Authored-By: N/A", comment, ""))
        path = self.repo / "editor message"
        path.write_text(message, encoding="utf-8")
        result = subprocess.run(
            [str(self.repo / "tools/githooks/commit-msg"), str(path)],
            cwd=self.repo, env=self.environ, text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(path.read_text(encoding="utf-8"), message)

    def test_rejects_73_column_subject(self):
        # docs/style.md, Commit subject: at most 72 columns.
        subject = "25.140: " + "x" * 65
        self.assertEqual(len(subject), 73)
        result = self.commit_message(subject + "\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("subject is 73 columns (max 72)", result.stderr)
        self.assertIn(subject, result.stderr)

    def test_rejects_long_body(self):
        # docs/style.md, Commit body: unquoted prose wraps at 72 columns.
        message = ("25.140: tools: short\n\n" + "x" * 73 +
                   "\n\nCo-Authored-By: N/A\n")
        result = self.commit_message(message)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("body line 2 is 73 columns (max 72)", result.stderr)

    def test_accepts_boundary_widths_without_final_newline(self):
        # docs/style.md, Docs and commits: subject and prose limits are 72.
        subject = "25.140: " + "x" * 64
        result = self.commit_message(subject + "\n\n" + "x" * 72 +
                                     "\n\nCo-Authored-By: N/A")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_hook_fails_when_message_file_is_missing(self):
        result = subprocess.run(
            [str(self.repo / "tools/githooks/commit-msg"), "missing message"],
            cwd=self.repo, env=self.environ, text=True, capture_output=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("missing message", result.stderr)

    def test_installer_uses_invoking_checkout_idempotently(self):
        self.git("config", "core.hooksPath", "old-hooks", check=True)
        other = self.repo / "other"
        other.mkdir()
        subprocess.run(["git", "init", "-q", str(other)],
                       env=self.environ, check=True)
        for _ in range(2):
            subprocess.run([str(self.repo / "tools/install_hooks.sh")],
                           cwd=other, env=self.environ, check=True)
        result = subprocess.run(
            ["git", "config", "--local", "--get-all", "core.hooksPath"],
            cwd=other, env=self.environ, text=True, capture_output=True,
            check=True)
        self.assertEqual(result.stdout.strip(), "tools/githooks")
        self.assertEqual(self.git("config", "--local", "core.hooksPath",
                                  check=True).stdout.strip(), "old-hooks")

    def test_installer_uses_bazel_workspace_not_runfiles_directory(self):
        self.git("config", "core.hooksPath", "old-hooks", check=True)
        with tempfile.TemporaryDirectory() as runfiles:
            environ = dict(self.environ,
                           BUILD_WORKSPACE_DIRECTORY=str(self.repo))
            subprocess.run(
                [str(self.repo / "tools/install_hooks.sh")], cwd=runfiles,
                env=environ, check=True)
        self.assertEqual(self.git("config", "--local", "core.hooksPath",
                                  check=True).stdout.strip(), "tools/githooks")

    def assert_installer_fails_outside_a_checkout(self):
        # git does not search above GIT_CEILING_DIRECTORIES (git(1),
        # "Environment Variables", https://git-scm.com/docs/git), so a
        # repository above TMPDIR is not found.
        with tempfile.TemporaryDirectory() as outside:
            result = subprocess.run(
                [str(self.repo / "tools/install_hooks.sh")], cwd=outside,
                env=dict(self.environ, BUILD_WORKSPACE_DIRECTORY=outside,
                         GIT_CEILING_DIRECTORIES=os.path.dirname(outside)),
                text=True, capture_output=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("--local can only be used inside a git repository",
                      result.stderr)

    def test_installer_propagates_git_failure_outside_a_checkout(self):
        self.assert_installer_fails_outside_a_checkout()

    def test_that_test_does_not_depend_on_where_tmpdir_is(self):
        # A worker's TMPDIR is inside its lane, a repository: the check
        # above must pass there too.
        with mock.patch.dict(os.environ, {"TMPDIR": str(self.repo)}), \
                mock.patch.object(tempfile, "tempdir", None):
            self.assert_installer_fails_outside_a_checkout()


if __name__ == "__main__":
    unittest.main()
