# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Checks tracked hooks and their installer with real Git commits."""

import os
from pathlib import Path
import re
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
        # A lane's origin is the main checkout, a local path, and main its
        # branch: here the repository itself.
        self.git("symbolic-ref", "HEAD", "refs/heads/main", check=True)
        self.git("remote", "add", "origin", str(self.repo), check=True)
        source = Path(__file__).absolute().parent
        # The installer is a binary, and puts the commit_subjects and
        # presubmit binaries that sit beside it where the hooks look.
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
            "os.execv(%r, [%r, '--commit-msg'])\n"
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
        and has the presubmit's record, with the guard on. Returns the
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
        record = self.repo / ".git/dcfs-presubmit/passed" / (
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

    def main_whose_branch_is_on_github(self):
        """main_with_a_passed_branch without the record, and `feature` as main
        in another repository, which is origin."""
        old, new = self.main_with_a_passed_branch()
        (self.repo / ".git/dcfs-presubmit/passed" /
         ("%s..%s" % (old, new))).unlink()
        github = tempfile.TemporaryDirectory(prefix="github ")
        self.addCleanup(github.cleanup)
        self.git("init", "-q", "--bare", github.name, check=True)
        self.git("push", "-q", github.name, "feature:main", check=True)
        self.git("remote", "set-url", "origin", github.name, check=True)
        return old, new

    def assert_main_moves(self, target, old, new):
        result = self.git("merge", "--ff-only", target)
        if new is None:
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("the presubmit has not passed", result.stderr)
            self.assertIn("nor did a fetch find it on origin/main",
                          result.stderr)
        else:
            self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(
            self.git("rev-parse", "main", check=True).stdout.strip(),
            new or old)

    def test_main_follows_what_a_fetch_found_on_origin(self):
        # The merge queue submits on GitHub, so no presubmit here records its
        # pass.
        for fetch in (("fetch", "-q", "origin"),
                      ("fetch", "-q", "origin", "main"),
                      ("fetch",), ("fetch", "--prune", "origin")):
            with self.subTest(fetch=fetch):
                self.setUp()
                old, new = self.main_whose_branch_is_on_github()
                self.git(*fetch, check=True)
                self.assert_main_moves("origin/main", old, new)

    def test_a_local_commit_on_top_of_origin_needs_the_presubmit(self):
        old, _ = self.main_whose_branch_is_on_github()
        self.git("fetch", "-q", "origin", check=True)
        self.git("switch", "-q", "feature", check=True)
        self.assertEqual(self.commit_message(
            "tools: d\n\nBody.\n\nCo-Authored-By: N/A\n").returncode, 0)
        self.git("switch", "-q", "main", check=True)
        self.assert_main_moves("feature", old, None)

    def test_an_origin_main_that_no_fetch_moved_counts_for_nothing(self):
        old, _ = self.main_whose_branch_is_on_github()
        self.git("update-ref", "-m", "by hand", "refs/remotes/origin/main",
                 "feature", check=True)
        self.assert_main_moves("origin/main", old, None)

    def test_a_fetch_of_another_branch_as_origin_main_counts_for_nothing(self):
        for place in ("origin", "."):
            with self.subTest(place=place):
                self.setUp()
                old, _ = self.main_whose_branch_is_on_github()
                self.git("push", "-q", "origin", "feature:other", check=True)
                branch = "other" if place == "origin" else "feature"
                self.git("fetch", place,
                         "+%s:refs/remotes/origin/main" % branch, check=True)
                self.assert_main_moves("origin/main", old, None)

    def test_after_a_push_the_refusal_says_how_to_fetch_again(self):
        # A fetch that finds origin/main where the push put it writes nothing.
        old, new = self.main_whose_branch_is_on_github()
        self.git("push", "-q", "origin", "feature:main", check=True)
        self.git("fetch", "origin", check=True)
        self.assertEqual(
            self.git("log", "-g", "-1", "--format=%gs", "origin/main",
                     check=True).stdout, "update by push\n")
        result = self.git("merge", "--ff-only", "origin/main")
        self.assertNotEqual(result.returncode, 0)
        advice = re.search(r"if it was submitted on GitHub, `([^`]*)`",
                           result.stderr)
        self.assertIsNotNone(advice, result.stderr)
        self.git("stash", check=True)
        subprocess.run(["bash", "-c", advice[1]], cwd=self.repo,
                       env=self.environ, capture_output=True, check=True)
        self.assert_main_moves("origin/main", old, new)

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
        self.assertIn(
            "see docs/rules/process/main-checkout-never-dirty.md",
            result.stderr)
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
        # dirt away either (submitting.md: `git stash`, check, drop).
        old, new = self.main_with_a_passed_branch()
        (self.repo / ".git/dcfs-presubmit/passed" /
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
            "run the presubmit again", result.stderr)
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

    def test_a_guarded_install_removes_the_old_programs(self):
        # A copy left in the hooks would run for whoever still types its path.
        common = self.git("rev-parse", "--path-format=absolute",
                          "--git-common-dir", check=True).stdout.strip()
        hooks = os.path.join(common, "hooks")
        os.makedirs(hooks, exist_ok=True)
        olds = [os.path.join(hooks, name)
                for name in ("history_gate", "history_gate.sh")]
        for old in olds:
            with open(old, "w") as stale:
                stale.write("")
        subprocess.run([self.installer, "--guard-main"], cwd=self.repo,
                       env=self.environ, check=True)
        self.assertEqual([old for old in olds if os.path.exists(old)], [])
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

    # The commit-msg hook also runs the presubmit's Weakens: and Grows:
    # checks over the commit as it will be (commit_subjects_hook.h).

    GOOD = "25.1: %s\n\nBody.\n\nCo-Authored-By: N/A\n"
    TESTS = ("class T:\n"
             "    def test_one(self):\n        self.assertEqual(1, 1)\n"
             "    def test_two(self):\n        self.assertEqual(2, 2)\n")

    def write(self, path, text):
        target = self.repo / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding="utf-8")

    def commit_files(self, files, subject="change", *args, trailers=""):
        for path, text in files.items():
            self.write(path, text)
            self.git("add", path, check=True)
        message = ("25.1: %s\n\nBody.\n\n%sCo-Authored-By: N/A\n"
                   % (subject, trailers))
        return self.git("commit", "-q", "-F", "-", *args, input=message)

    def with_tests(self):
        """A repository whose HEAD has tools/a_test.py with two tests."""
        done = self.commit_files({"tools/a_test.py": self.TESTS}, "add")
        self.assertEqual(done.returncode, 0, done.stderr)

    def drop_second_test(self, *args, trailers=""):
        return self.commit_files(
            {"tools/a_test.py": self.TESTS.split("    def test_two")[0]},
            "drop", *args, trailers=trailers)

    def head(self):
        return self.git("rev-parse", "HEAD", check=True).stdout.strip()

    def test_a_deleted_test_without_weakens_is_refused_at_commit(self):
        self.with_tests()
        before = self.head()
        result = self.drop_second_test()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("weakens_tool refuses this commit", result.stderr)
        self.assertIn("test_two", result.stderr)
        self.assertIn("; fix: ", result.stderr)
        self.assertIn("; see docs/rules/process/test-weakening.md",
                      result.stderr)
        self.assertEqual(self.head(), before)

    def test_a_deleted_test_with_weakens_is_accepted(self):
        self.with_tests()
        result = self.drop_second_test(trailers="Weakens: it is covered\n")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_a_change_to_a_file_no_test_reads_needs_no_weakens(self):
        # russ, 2026-12-18: "Fix the weakens trailer so it's only needed on
        # weakening tests".
        self.with_tests()
        result = self.commit_files({"tools/a_tool.py": "x = 1\n"})
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, "")

    def test_commit_a_reads_the_work_tree_through_its_own_index(self):
        # git-commit(1): -a and a path commit with a temporary index, which
        # GIT_INDEX_FILE names for the hook.
        self.with_tests()
        self.write("tools/a_test.py", self.TESTS.split("    def test_two")[0])
        result = self.git("commit", "-q", "-a", "-F", "-",
                          input=self.GOOD % "drop")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("weakens_tool refuses", result.stderr)

    def test_a_path_commit_leaves_out_the_other_staged_weakening(self):
        self.with_tests()
        self.write("tools/a_test.py", self.TESTS.split("    def test_two")[0])
        self.git("add", "tools/a_test.py", check=True)
        self.write("tools/b.py", "y = 1\n")
        self.git("add", "tools/b.py", check=True)
        result = self.git("commit", "-q", "-F", "-", "tools/b.py",
                          input=self.GOOD % "other")
        self.assertEqual(result.returncode, 0, result.stderr)

    def amend_message_only(self, subject):
        return self.git("commit", "-q", "--amend", "-F", "-",
                        input=self.GOOD % subject)

    def test_an_amend_that_drops_a_test_the_commit_added_is_accepted(self):
        # The hook cannot see an amend: it judges the commit against HEAD,
        # where the test is a deleted one, and again against HEAD~1, where
        # the commit adds the file (what the presubmit will see).
        self.write("tools/a_test.py", "x = 1\n")
        self.git("add", "tools/a_test.py", check=True)
        self.git("commit", "-q", "-F", "-", input=self.GOOD % "base",
                 check=True)
        self.commit_files({"tools/b_test.py": self.TESTS}, "add b")
        self.write("tools/b_test.py", self.TESTS.split("    def test_two")[0])
        self.git("add", "tools/b_test.py", check=True)
        result = self.git("commit", "-q", "--amend", "--no-edit")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_an_amend_of_an_ordinary_weakening_is_still_refused(self):
        self.with_tests()
        self.commit_files({"tools/a_test.py": self.TESTS + "\n"}, "touch")
        self.drop_second_test(trailers="Weakens: covered\n")
        before = self.head()
        self.write("tools/a_test.py", "x = 1\n")
        self.git("add", "tools/a_test.py", check=True)
        result = self.git("commit", "-q", "--amend", "-F", "-",
                          input=self.GOOD % "drop all")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("weakens_tool refuses", result.stderr)
        self.assertEqual(self.head(), before)

    def test_a_message_only_amend_of_a_weakens_commit_is_accepted(self):
        self.with_tests()
        result = self.drop_second_test(trailers="Weakens: it is covered\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        result = self.git(
            "commit", "-q", "--amend", "-F", "-",
            input=(self.GOOD % "drop").replace(
                "Co-Authored", "Weakens: it is covered\nCo-Authored"))
        self.assertEqual(result.returncode, 0, result.stderr)

    def list_commit(self, rows, trailers=""):
        return self.commit_files(
            {"tools/x_list.txt": "# shrink-only: lines\n" + rows},
            "list", trailers=trailers)

    def test_a_grown_list_without_grows_is_refused_at_commit(self):
        self.assertEqual(self.list_commit("a\n").returncode, 0)
        result = self.list_commit("a\nb\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("grows_tool refuses this commit", result.stderr)
        self.assertIn("; see docs/rules/process/test-weakening.md",
                      result.stderr)

    def test_a_message_only_amend_of_a_grows_commit_is_accepted(self):
        # Against HEAD the list did not grow, so the trailer is stale; the
        # presubmit judges it against HEAD~1, where it grew.
        self.assertEqual(self.list_commit("a\n").returncode, 0)
        result = self.list_commit(
            "a\nb\n", trailers="Grows: tools/x_list.txt a reason\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        result = self.git(
            "commit", "-q", "--amend", "-F", "-",
            input=(self.GOOD % "list again").replace(
                "Co-Authored",
                "Grows: tools/x_list.txt a reason\nCo-Authored"))
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_a_merge_commit_and_a_first_commit_are_let_through(self):
        self.with_tests()
        self.git("branch", "-M", "main", check=True)
        self.git("switch", "-q", "-c", "side", check=True)
        done = self.drop_second_test(trailers="Weakens: it is covered\n")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.git("switch", "-q", "main", check=True)
        self.commit_files({"tools/c.py": "z = 1\n"}, "other")
        result = self.git("merge", "--no-ff", "-q", "-m",
                          self.GOOD % "merge side", "side")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, "")

    def test_a_first_commit_is_let_through(self):
        with tempfile.TemporaryDirectory() as fresh:
            subprocess.run(["git", "init", "-q", fresh], env=self.environ,
                           check=True)
            os.makedirs(fresh + "/tools/githooks")
            shutil.copy2(self.repo / "tools/githooks/commit-msg",
                         fresh + "/tools/githooks/commit-msg")
            subprocess.run([self.installer], cwd=fresh, env=self.environ,
                           check=True)
            Path(fresh, "tools/a_test.py").write_text(self.TESTS)
            subprocess.run(["git", "add", "-A"], cwd=fresh, env=self.environ,
                           check=True)
            first = subprocess.run(
                ["git", "commit", "-q", "-F", "-"], cwd=fresh,
                env=self.environ, input=self.GOOD % "first", text=True,
                capture_output=True)
        self.assertEqual(first.returncode, 0, first.stderr)
        self.assertEqual(first.stderr, "")

    def hooks_dir(self):
        return self.installed_checker().parent

    def test_a_missing_tool_warns_and_lets_the_commit_through(self):
        self.with_tests()
        (self.hooks_dir() / "weakens_tool").unlink()
        result = self.drop_second_test()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr.count("\n"), 1, result.stderr)
        self.assertIn("weakens_tool", result.stderr)
        self.assertIn("bazel run //tools:install_hooks", result.stderr)

    def test_a_stale_tool_warns_and_lets_the_commit_through(self):
        self.with_tests()
        self.commit_files({"tools/weakens_extra.cc": "// newer\n"}, "src")
        os.utime(self.hooks_dir() / "weakens_tool", (1, 1))
        result = self.drop_second_test()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr.count("\n"), 1, result.stderr)
        self.assertIn("bazel run //tools:install_hooks", result.stderr)

    def test_a_tool_that_cannot_judge_warns_and_lets_the_commit_through(self):
        self.with_tests()
        tool = self.hooks_dir() / "weakens_tool"
        tool.unlink()
        # A program that exits 1 for any arguments: neither a verdict nor 0.
        shutil.copy2(shutil.which("false"), tool)
        result = self.drop_second_test()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("weakens_tool", result.stderr)
        self.assertIn("exit 1", result.stderr)

    def case_file(self, *names):
        return "class T:\n" + "".join(
            "    def test_%s(self):\n        self.assertEqual(1, 1)\n" % name
            for name in names)

    def set_main(self):
        """The branch main stays here; the work goes on a branch off it."""
        self.git("switch", "-q", "-c", "work", check=True)

    def test_a_case_an_earlier_commit_of_the_branch_added_is_no_refusal(self):
        # The presubmit judges the branch as one range: a test case the branch
        # added is no finding when a later commit drops it, as it is not
        # when the commit is judged alone against its parent.
        self.commit_files({"tools/base.py": "x = 1\n"}, "base")
        self.set_main()
        self.commit_files(
            {"tools/a_test.py": self.case_file("one", "two")}, "add")
        self.commit_files({"tools/other.py": "y = 1\n"}, "touch")
        result = self.commit_files(
            {"tools/a_test.py": self.case_file("one")}, "drop")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_a_weakens_line_of_an_earlier_commit_of_the_branch_waives(self):
        self.commit_files(
            {"tools/a_test.py": self.case_file("one", "two", "three")}, "base")
        self.set_main()
        done = self.commit_files(
            {"tools/a_test.py": self.case_file("two", "three")}, "drop one",
            trailers="Weakens: test_one and test_two are covered elsewhere\n")
        self.assertEqual(done.returncode, 0, done.stderr)
        result = self.commit_files(
            {"tools/a_test.py": self.case_file("three")}, "drop two")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_an_ordinary_weakening_on_a_branch_is_still_refused(self):
        self.commit_files(
            {"tools/a_test.py": self.case_file("one", "two")}, "base")
        self.set_main()
        self.commit_files({"tools/other.py": "y = 1\n"}, "unrelated")
        before = self.head()
        result = self.commit_files(
            {"tools/a_test.py": self.case_file("one")}, "drop")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("weakens_tool refuses this commit", result.stderr)
        self.assertEqual(self.head(), before)

    def test_a_branch_whose_main_is_unknown_is_let_through_with_a_warning(self):
        # No origin, one that is no local path, or no main in it: the hook
        # cannot tell what the branch is, and a false refusal is worse than a
        # miss.
        self.with_tests()
        self.commit_files({"tools/other.py": "y = 1\n"}, "touch")
        self.git("remote", "set-url", "origin", "git@example.com:x/y.git",
                 check=True)
        result = self.drop_second_test()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("cannot tell what main is", result.stderr)
        self.assertIn("is not a local path", result.stderr)
        self.git("remote", "remove", "origin", check=True)
        result = self.commit_files({"tools/a_test.py": "x = 1\n"}, "again")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("there is no remote origin", result.stderr)

    def test_a_stale_main_ref_is_refreshed_from_a_local_origin(self):
        # Lanes fetch from each other and seldom from origin, so origin/main
        # is far behind: a Weakens: line of any commit since would waive the
        # whole range. The hook fetches it once, from a local origin only.
        with tempfile.TemporaryDirectory(prefix="origin ") as origin:
            def at(*args, **kwargs):
                return subprocess.run(
                    ["git", "-C", origin, *args], env=self.environ,
                    text=True, capture_output=True, check=True, **kwargs)
            at("init", "-q")
            at("symbolic-ref", "HEAD", "refs/heads/main")
            hooks = Path(origin, "tools/githooks")
            hooks.mkdir(parents=True)
            for name in ("commit-msg", "reference-transaction"):
                shutil.copy2(self.repo / "tools/githooks" / name,
                             hooks / name)
            Path(origin, "tools/a_test.py").write_text(self.case_file("one", "two"))
            Path(origin, "tools/z_test.py").write_text(self.case_file("one", "two"))
            at("add", "-A")
            at("commit", "-q", "-m", "m0")
            old = at("rev-parse", "HEAD").stdout.strip()
            Path(origin, "tools/z_test.py").write_text(self.case_file("one"))
            at("commit", "-qam", "m1\n\nWeakens: unrelated\n")
            waived = at("rev-parse", "HEAD").stdout.strip()
            Path(origin, "tools/m2.py").write_text("m = 2\n")
            at("add", "-A")
            at("commit", "-q", "-m", "m2")
            self.git("remote", "set-url", "origin", origin, check=True)
            self.git("fetch", "-q", "--no-write-fetch-head", "origin",
                     check=True)
            # The lane's branch has the waived commit; its origin/main has
            # not: it was last fetched before it.
            self.git("update-ref", "refs/remotes/origin/main", old,
                     check=True)
            self.git("checkout", "-q", "-f", "-b", "work", waived, check=True)
            self.commit_files({"tools/b.py": "b = 1\n"}, "unrelated")
            before = self.head()
            result = self.commit_files(
                {"tools/a_test.py": self.case_file("one")}, "drop")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("weakens_tool refuses this commit", result.stderr)
            self.assertEqual(self.head(), before)
            self.assertFalse((self.repo / ".git/FETCH_HEAD").exists())


if __name__ == "__main__":
    unittest.main()
