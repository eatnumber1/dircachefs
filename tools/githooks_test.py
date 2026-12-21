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
                            # No background maintenance or gc in the repo.
                            GIT_CONFIG_COUNT="2",
                            GIT_CONFIG_KEY_0="maintenance.auto",
                            GIT_CONFIG_VALUE_0="false",
                            GIT_CONFIG_KEY_1="gc.auto",
                            GIT_CONFIG_VALUE_1="0",
                            GIT_AUTHOR_NAME="Test",
                            GIT_AUTHOR_EMAIL="t@example.com",
                            GIT_COMMITTER_NAME="Test",
                            GIT_COMMITTER_EMAIL="t@example.com")
        self.git("init", "-q", check=True)
        source = Path(__file__).absolute().parent
        # The installer is a binary, and puts the commit_subjects and
        # history_gate binaries that sit beside it where the hooks look.
        self.installer = str(source / "install_hooks")
        for path in ("tools/githooks/commit-msg",
                     "tools/githooks/reference-transaction"):
            destination = self.repo / path
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source.parent / path, destination)
            # A runfile is read-only where Bazel stages it (CI's sandbox):
            # the installer copies the hook with its mode and a second
            # install overwrites it, which a read-only copy refuses.
            destination.chmod(0o755)
        subprocess.run([self.installer], cwd=self.repo, env=self.environ,
                       check=True)

    def git(self, *args, **kwargs):
        return subprocess.run(
            ["git", *args], cwd=self.repo, env=self.environ,
            text=True, capture_output=True, **kwargs)

    def commit_message(self, message):
        return self.git("commit", "--allow-empty", "-F", "-", input=message)

    def test_the_fixture_repo_runs_no_background_git_work(self):
        for key, value in (("maintenance.auto", "false"), ("gc.auto", "0")):
            done = self.git("config", "--get", key)
            self.assertEqual(value, done.stdout.strip())

    def test_accepts_good_message(self):
        message = ("25.140: tools: good message\n\nShort body.\n\n"
                   "Co-Authored-By: N/A\n")
        result = self.commit_message(message)
        self.assertEqual(result.returncode, 0, result.stderr)

    def through_bazel(self, fails=False):
        """A fake Bazel wrapper: it logs its arguments, prints Bazel-like
        noise, and runs the installer it was asked to build (or the checker,
        for a run of //tools:commit_subjects); with `fails`, the build fails."""
        agents = self.repo / "tools/agents"
        agents.mkdir(parents=True, exist_ok=True)
        checker = Path(__file__).absolute().parent / "commit_subjects"
        (agents / "bazel_gate.py").write_text(
            "import os, subprocess, sys\n"
            "open(%r, 'a').write(' '.join(sys.argv[1:]) + '\\n')\n"
            "print('INFO: Streaming build results to: https://bb/inv/1',\n"
            "      file=sys.stderr)\n"
            "if %r:\n"
            "    print('ERROR: the build broke', file=sys.stderr)\n"
            "    sys.exit(1)\n"
            "if '//tools:install_hooks' in sys.argv:\n"
            "    sys.exit(subprocess.run([%r]).returncode)\n"
            "os.execv(%r, [%r, '--stdin-messages'])\n"
            % (str(self.repo / "bazel.log"), fails, self.installer,
               str(checker), str(checker)),
            encoding="utf-8")
        return self.repo / "bazel.log"

    def installed_checker(self):
        common = self.git("rev-parse", "--path-format=absolute",
                          "--git-common-dir", check=True).stdout.strip()
        return Path(common) / "dcfs-hooks/commit_subjects"

    def test_installed_checker_runs_without_bazel(self):
        log = self.through_bazel()
        result = self.commit_message("25.1: good\n\nCo-Authored-By: N/A\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(log.exists())

    def assert_installs_quietly_once(self, log):
        # The checker is installed through Bazel, whose output is kept out of
        # the commit's: only the hook's note is shown. The next commit takes
        # the installed copy.
        result = self.commit_message("25.1: good\n\nCo-Authored-By: N/A\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("commit-msg:", result.stderr)
        self.assertNotIn("Streaming build results", result.stderr)
        self.assertEqual(log.read_text().count("//tools:install_hooks"), 1)
        result = self.commit_message("25.1: bad\n\nBody.\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("missing Co-Authored-By trailer", result.stderr)
        self.assertEqual(log.read_text().count("\n"), 1)

    def test_missing_checker_is_installed_through_bazel(self):
        log = self.through_bazel()
        self.installed_checker().unlink()
        self.assert_installs_quietly_once(log)

    def test_checker_older_than_its_source_is_installed_through_bazel(self):
        log = self.through_bazel()
        source = self.repo / "tools/commit_subjects.cc"
        source.write_text("// newer than the installed copy\n",
                          encoding="utf-8")
        installed = self.installed_checker()
        os.utime(installed, (1, 1))
        self.assert_installs_quietly_once(log)

    def test_the_guarded_checkout_runs_the_checker_without_installing(self):
        # A plain install would point the guarded checkout's hooks back at the
        # tree, away from the guard's copies: there the checker only runs.
        subprocess.run([self.installer, "--guard-main"], cwd=self.repo,
                       env=self.environ, check=True)
        hooks = self.git("config", "core.hooksPath", check=True).stdout
        log = self.through_bazel()
        self.installed_checker().unlink()
        self.git("checkout", "-q", "-b", "work", check=True)
        result = self.commit_message("25.1: good\n\nCo-Authored-By: N/A\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("//tools:commit_subjects", log.read_text())
        self.assertNotIn("//tools:install_hooks", log.read_text())
        self.assertEqual(
            self.git("config", "core.hooksPath", check=True).stdout, hooks)

    def test_a_failed_install_shows_bazel_and_refuses(self):
        self.through_bazel(fails=True)
        self.installed_checker().unlink()
        result = self.commit_message("25.1: good\n\nCo-Authored-By: N/A\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("ERROR: the build broke", result.stderr)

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

    def main_with_a_passed_branch(self):
        """A repository on main whose branch `feature` adds `feature.txt`
        and has the history gate's record, with the guard on. Returns the
        tip of main (OLD) and of `feature` (NEW)."""
        message = "25.140: tools: c\n\nBody.\n\nCo-Authored-By: N/A\n"
        # The copied hooks are the scratch repository's own, not dirt.
        (self.repo / ".git/info/exclude").write_text(
            "/tools/\n/.github/\n", encoding="utf-8")
        (self.repo / "base.txt").write_text("base\n", encoding="utf-8")
        self.git("add", "base.txt", check=True)
        self.git("commit", "-q", "-F", "-", input=message, check=True)
        self.git("branch", "-M", "main", check=True)
        self.git("switch", "-q", "-c", "feature", check=True)
        (self.repo / "feature.txt").write_text("feature\n", encoding="utf-8")
        self.git("add", "feature.txt", check=True)
        self.git("commit", "-q", "-F", "-", input=message, check=True)
        self.git("switch", "-q", "main", check=True)
        old = self.git("rev-parse", "main", check=True).stdout.strip()
        new = self.git("rev-parse", "feature", check=True).stdout.strip()
        record = self.repo / ".git/dcfs-history-gate/passed" / (
            "%s..%s" % (old, new))
        record.parent.mkdir(parents=True)
        record.touch()
        self.git("config", "dcfs.guardMain", "true", check=True)
        return old, new

    def test_fast_forward_of_main_from_a_clean_checkout_is_allowed(self):
        _, new = self.main_with_a_passed_branch()
        result = self.git("merge", "--ff-only", "feature")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(
            self.git("rev-parse", "main", check=True).stdout.strip(), new)

    def assert_dirty_checkout_refuses_the_move(self, dirty):
        # rule-main-checkout-never-dirty: nothing else is written in the
        # main checkout when main moves.
        old, _ = self.main_with_a_passed_branch()
        dirty()
        result = self.git("merge", "--ff-only", "feature")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("refused to move main", result.stderr)
        self.assertIn("not clean", result.stderr)
        self.assertIn("git stash", result.stderr)
        self.assertNotIn("reset", result.stderr)
        self.assertEqual(
            self.git("rev-parse", "main", check=True).stdout.strip(), old)

    def test_main_does_not_move_over_an_edited_tracked_file(self):
        self.assert_dirty_checkout_refuses_the_move(
            lambda: (self.repo / "base.txt").write_text(
                "edited\n", encoding="utf-8"))

    def test_main_does_not_move_over_a_staged_change(self):
        # Only the index differs from NEW: the work tree has base.txt's
        # content again, so only `git diff --cached` sees it.
        def stage():
            (self.repo / "base.txt").write_text("staged\n", encoding="utf-8")
            self.git("add", "base.txt", check=True)
            (self.repo / "base.txt").write_text("base\n", encoding="utf-8")
        self.assert_dirty_checkout_refuses_the_move(stage)

    def test_dirty_checkout_without_a_record_is_told_to_stash(self):
        # The record check refuses first; its advice must not throw the
        # dirt away either (AGENTS.md: `git stash`, check, drop).
        old, new = self.main_with_a_passed_branch()
        (self.repo / ".git/dcfs-history-gate/passed" /
         ("%s..%s" % (old, new))).unlink()
        (self.repo / "stray.txt").write_text("stray\n", encoding="utf-8")
        result = self.git("merge", "--ff-only", "feature")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("stash", result.stderr)
        self.assertNotIn("reset", result.stderr)

    def test_main_does_not_move_over_an_untracked_file(self):
        self.assert_dirty_checkout_refuses_the_move(
            lambda: (self.repo / "stray.txt").write_text(
                "stray\n", encoding="utf-8"))

    def test_main_is_never_deleted(self):
        self.main_with_a_passed_branch()
        result = self.git("update-ref", "-d", "refs/heads/main")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(
            "refused to move main: main is never deleted; fix: do not delete "
            "main", result.stderr)

    def test_main_only_fast_forwards(self):
        old, _ = self.main_with_a_passed_branch()
        tree = self.git("mktree", input="", check=True).stdout.strip()
        unrelated = self.git(
            "commit-tree", tree, "-m", "unrelated", check=True).stdout.strip()
        result = self.git("update-ref", "refs/heads/main", unrelated)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(
            "(main only fast-forwards); fix: rebase the lane on main, then "
            "gate again", result.stderr)
        self.assertEqual(
            self.git("rev-parse", "main", check=True).stdout.strip(), old)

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
            subprocess.run([self.installer],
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
                [self.installer], cwd=runfiles,
                env=environ, check=True)
        self.assertEqual(self.git("config", "--local", "core.hooksPath",
                                  check=True).stdout.strip(), "tools/githooks")

    def test_git_gc_in_the_guarded_checkout_does_not_trip_the_guard(self):
        # pack-refs, which `git gc` runs, prunes main's loose ref in a
        # transaction the hook reads as main's deletion (new all zeros); at
        # "prepared" it cannot tell that from `git branch -D main`, so the
        # guarded checkout packs no refs (gc.packRefs false).
        _, new = self.main_with_a_passed_branch()
        subprocess.run([self.installer,
                        "--guard-main"], cwd=self.repo, env=self.environ,
                       check=True)
        self.git("merge", "--ff-only", "feature", check=True)
        result = self.git("gc", "--quiet")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("refused", result.stderr)
        self.assertEqual(
            self.git("rev-parse", "main", check=True).stdout.strip(), new)

    def test_a_guarded_install_removes_the_old_shell_gate(self):
        # The shell gate is gone from the tree: a copy left in the hooks
        # would run the old script for whoever still types its path.
        common = self.git("rev-parse", "--path-format=absolute",
                          "--git-common-dir", check=True).stdout.strip()
        old = os.path.join(common, "hooks", "history_gate.sh")
        os.makedirs(os.path.dirname(old), exist_ok=True)
        with open(old, "w") as stale:
            stale.write("")
        subprocess.run([self.installer, "--guard-main"], cwd=self.repo,
                       env=self.environ, check=True)
        self.assertFalse(os.path.exists(old))
        # Installing again, with nothing to remove, still succeeds.
        subprocess.run([self.installer, "--guard-main"], cwd=self.repo,
                       env=self.environ, check=True)

    def assert_installer_fails_outside_a_checkout(self):
        # git does not search above GIT_CEILING_DIRECTORIES (git(1),
        # "Environment Variables", https://git-scm.com/docs/git), so a
        # repository above TMPDIR is not found.
        with tempfile.TemporaryDirectory() as outside:
            result = subprocess.run(
                [self.installer], cwd=outside,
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
