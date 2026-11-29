# SPDX-License-Identifier: MIT
"""Tests for screen_driver: blind model-screen runs on git-archive snapshots."""

import contextlib
import datetime
import io
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock

from tools.agents import foreman
from tools.agents import screen_driver
from tools.agents import slice_score

LEDGER = "docs/plan/review-findings"
OLD_LEDGER = "docs/plan/review-findings.tsv"
BASE_REVIEW = "F0/rev-1.tsv"
TIP_REVIEW = "F1/rev-1.tsv"
TEMPLATE = (
    "Review the change.\n"
    "Change under review: BASE..TIP = @BASE@..@TIP@.\n"
    "Your lane is /home/russ/Sources/dircachefs/lanes/lane-14.\n"
    "The change under review is the commit range BASE..TIP. Run git.\n"
    "Read the files it touches in full\n"
    "wherever the diff needs context.\n"
    "Then answer.\n")


def git(repo, *args, stdin=None):
    return subprocess.run(["git", "-C", repo, *args], input=stdin,
                          capture_output=True, text=True,
                          check=True).stdout.strip()


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def make_repo(root):
    """A repository with BASE, then TIP adding calc.py and a ledger row."""
    repo = os.path.join(root, "repo")
    os.makedirs(repo)
    git(repo, "init", "-q", "-b", "main")
    git(repo, "config", "user.email", "t@example.com")
    git(repo, "config", "user.name", "T")
    git(repo, "config", "commit.gpgsign", "false")
    write(os.path.join(repo, "README.md"), "base\n")
    write(os.path.join(repo, LEDGER, BASE_REVIEW), "R0\tF0\told finding\n")
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "base")
    base = git(repo, "rev-parse", "HEAD")
    write(os.path.join(repo, "calc.py"),
          "def under(a, b):\n    return a < b\n")
    write(os.path.join(repo, LEDGER, TIP_REVIEW),
          "R1\tF1\tthe key: under is right\n")
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "F1: add under\n\nThe body says why.")
    tip = git(repo, "rev-parse", "HEAD")
    return repo, base, tip


def make_corpus(root, base, tip):
    """A corpus with a clean unit k01 and a seeded unit s01 on TIP."""
    corpus = os.path.join(root, "corpus")
    write(os.path.join(corpus, "cand", "s01.patch"),
          "--- a/calc.py\n+++ b/calc.py\n@@ -1,2 +1,2 @@\n"
          " def under(a, b):\n-    return a < b\n+    return a <= b\n")
    write(os.path.join(corpus, "CORPUS.tsv"),
          "id\tlabel\tkey\tbase\ttip\tpatch\tsource\n"
          f"s01\tFIX\tk\t{base}\t{tip}\tcand/s01.patch\tsurvival\n"
          f"k01\tMERGE\tk\t{base}\t{tip}\t\tsurvival\n")
    narrow = os.path.join(corpus, "narrow")
    write(os.path.join(narrow, "prompt-correctness.md"), TEMPLATE)
    write(os.path.join(narrow, "map.tsv"), "s01\tcorrectness\n"
          "k01\tcorrectness\n")
    return corpus


class Fixture(unittest.TestCase):

    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.root = d.name
        self.repo, self.base, self.tip = make_repo(self.root)
        self.corpus = make_corpus(self.root, self.base, self.tip)
        self.runs = os.path.join(self.root, "runs")

    def commit_rules(self):
        """A commit after TIP that adds the rules TIP predates."""
        write(os.path.join(self.repo, "docs", "rules", "checklist.md"),
              "the rules\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "F2: add the rules")
        return git(self.repo, "rev-parse", "HEAD")

    def objects(self):
        return sorted(git(self.repo, "rev-list", "--all", "--objects")
                      .splitlines())


class SnapshotTest(Fixture):

    def snap(self, patch=""):
        tree = os.path.join(self.root, "out", "tree")
        snap = screen_driver.snapshot(
            self.repo, self.base, self.tip,
            os.path.join(self.corpus, patch) if patch else "", tree, "u1")
        return tree, snap

    def test_the_tree_holds_tip_and_is_a_git_toplevel(self):
        tree, _ = self.snap()
        self.assertEqual(read(os.path.join(tree, "calc.py")),
                         "def under(a, b):\n    return a < b\n")
        self.assertEqual(os.path.realpath(git(tree, "rev-parse",
                                              "--show-toplevel")),
                         os.path.realpath(tree))

    def test_the_tree_has_one_commit_and_none_of_the_history(self):
        tree, snap = self.snap()
        self.assertEqual(git(tree, "rev-list", "--count", "HEAD"), "1")
        self.assertEqual(git(tree, "rev-parse", "HEAD"), snap.tip)
        for commit in (self.base, self.tip):
            res = subprocess.run(["git", "-C", tree, "cat-file", "-e",
                                  commit], capture_output=True, check=False)
            self.assertNotEqual(res.returncode, 0, commit)

    def test_the_commit_keeps_tips_message_and_author(self):
        tree, _ = self.snap()
        self.assertEqual(git(tree, "log", "-1", "--format=%B"),
                         git(self.repo, "log", "-1", "--format=%B", self.tip))
        self.assertEqual(git(tree, "log", "-1", "--format=%an %ae %aI"),
                         git(self.repo, "log", "-1", "--format=%an %ae %aI",
                             self.tip))

    def test_the_ledger_holds_no_review_even_in_the_commit(self):
        tree, snap = self.snap()
        self.assertFalse(os.path.exists(os.path.join(tree, LEDGER)))
        self.assertEqual(git(tree, "ls-tree", "-r", "--name-only", "HEAD",
                             "--", LEDGER), "")
        self.assertEqual(snap.ledger, "truncated")

    def test_a_tip_with_the_single_ledger_file_holds_none_of_its_rows(self):
        # Corpus commits from before F854 have docs/plan/review-findings.tsv
        # (docs/rules/process/track-review-findings.md): its rows are the
        # change's own findings too.
        git(self.repo, "rm", "-rq", LEDGER)
        write(os.path.join(self.repo, OLD_LEDGER),
              "id\tstep\tfinding\nR2\tF1\tthe old key: a < b\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "F1: the single file")
        self.tip = git(self.repo, "rev-parse", "HEAD")
        tree, snap = self.snap()
        self.assertEqual(snap.ledger, "truncated")
        self.assertFalse(os.path.exists(os.path.join(tree, OLD_LEDGER)))
        self.assertEqual(git(tree, "ls-tree", "-r", "--name-only", "HEAD",
                             "--", OLD_LEDGER), "")
        for root, dirs, files in os.walk(tree):
            dirs[:] = [d for d in dirs if d != ".git"]
            for name in files:
                with open(os.path.join(root, name), "rb") as f:
                    self.assertNotIn(b"the old key", f.read(),
                                     os.path.join(root, name))

    def test_a_tip_without_a_ledger_says_absent(self):
        git(self.repo, "rm", "-rq", LEDGER)
        git(self.repo, "commit", "-q", "-m", "drop the ledger")
        self.tip = git(self.repo, "rev-parse", "HEAD")
        tree, snap = self.snap()
        self.assertFalse(os.path.exists(os.path.join(tree, LEDGER)))
        self.assertEqual(snap.ledger, "absent")

    def test_the_screen_files_hold_the_diff_log_and_messages(self):
        tree, _ = self.snap()
        diff = read(os.path.join(tree, ".screen", "diff-u1.patch"))
        self.assertIn("+    return a < b", diff)
        self.assertIn("F1: add under",
                      read(os.path.join(tree, ".screen", "log-u1.txt")))
        self.assertIn("The body says why.",
                      read(os.path.join(tree, ".screen",
                                        "messages-u1.txt")))

    def test_no_file_of_the_tree_holds_tips_ledger_rows(self):
        # The rows BASE..TIP adds are the change's own review findings
        # (docs/rules/process/track-review-findings.md: rows go on the
        # step's own branch), so neither the tree nor the diff has them.
        tree, _ = self.snap()
        for root, dirs, files in os.walk(tree):
            dirs[:] = [d for d in dirs if d != ".git"]
            for name in files:
                with open(os.path.join(root, name), "rb") as f:
                    self.assertNotIn(b"the key", f.read(),
                                     os.path.join(root, name))
        self.assertNotIn(LEDGER, read(os.path.join(tree, ".screen",
                                                    "diff-u1.patch")))

    def test_the_tree_is_clean_with_its_screen_files_and_tmp(self):
        tree, _ = self.snap()
        self.assertTrue(os.path.isdir(os.path.join(tree, ".review", "tmp")))
        self.assertEqual(git(tree, "status", "--porcelain",
                             "--untracked-files=all"), "")

    def test_a_patch_is_folded_into_the_tree_and_the_diff(self):
        tree, _ = self.snap("cand/s01.patch")
        self.assertEqual(read(os.path.join(tree, "calc.py")),
                         "def under(a, b):\n    return a <= b\n")
        self.assertIn("+    return a <= b",
                      read(os.path.join(tree, ".screen", "diff-u1.patch")))

    def test_a_patch_writes_no_object_into_the_source_repository(self):
        before = self.objects()
        count = git(self.repo, "count-objects", "-v")
        self.snap("cand/s01.patch")
        self.assertEqual(self.objects(), before)
        self.assertEqual(git(self.repo, "count-objects", "-v"), count)

    def assert_tip_files_kept(self, tree, tip):
        """The tree has TIP's files outside docs/rules and the ledger."""
        def others(repo, commit):
            return [line for line in git(repo, "ls-tree", "-r", commit)
                    .splitlines()
                    if not line.split("\t", 1)[1].startswith(
                        ("docs/rules/", LEDGER))]
        self.assertEqual(others(tree, "HEAD"), others(self.repo, tip))
        self.assertEqual(read(os.path.join(tree, "calc.py")),
                         git(self.repo, "show", f"{tip}:calc.py") + "\n")

    def test_rules_replace_docs_rules_in_the_tree_and_its_commit(self):
        rules = self.commit_rules()
        tree = os.path.join(self.root, "out", "tree")
        screen_driver.snapshot(self.repo, self.base, self.tip, "", tree,
                               "u1", rules=rules)
        self.assert_tip_files_kept(tree, self.tip)
        self.assertEqual(read(os.path.join(tree, "docs", "rules",
                                           "checklist.md")), "the rules\n")
        self.assertEqual(git(tree, "ls-tree", "-r", "--name-only", "HEAD",
                             "--", "docs/rules"), "docs/rules/checklist.md")
        self.assertEqual(git(tree, "status", "--porcelain"), "")

    def test_rules_stay_out_of_the_diff_log_and_messages(self):
        rules = self.commit_rules()
        tree = os.path.join(self.root, "out", "tree")
        screen_driver.snapshot(self.repo, self.base, self.tip, "", tree,
                               "u1", rules=rules)
        screen = os.path.join(tree, ".screen")
        self.assertNotIn("docs/rules", read(os.path.join(screen,
                                                         "diff-u1.patch")))
        self.assertNotIn("add the rules",
                         read(os.path.join(screen, "log-u1.txt")))
        self.assertEqual(git(tree, "log", "-1", "--format=%B"),
                         git(self.repo, "log", "-1", "--format=%B", self.tip))

    def test_rules_and_a_patch_both_apply(self):
        rules = self.commit_rules()
        tree = os.path.join(self.root, "out", "tree")
        screen_driver.snapshot(
            self.repo, self.base, self.tip,
            os.path.join(self.corpus, "cand/s01.patch"), tree, "u1",
            rules=rules)
        self.assertEqual(read(os.path.join(tree, "calc.py")),
                         "def under(a, b):\n    return a <= b\n")
        self.assertTrue(os.path.isfile(os.path.join(
            tree, "docs", "rules", "checklist.md")))

    def test_rules_replace_the_rules_tip_has_exactly(self):
        # TIP's own docs/rules/ differs from the source checkout's HEAD,
        # as the old units' do: the overlay must not consult the checkout.
        # BASE has the old rules too, so the diff has none of them.
        rules_dir = os.path.join(self.repo, "docs", "rules")
        write(os.path.join(rules_dir, "kept.md"), "old kept\n")
        write(os.path.join(rules_dir, "gone.md"), "old gone\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "F0: old rules")
        base = git(self.repo, "rev-parse", "HEAD")
        write(os.path.join(self.repo, "calc.py"), "def over(a, b): pass\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "F1: change calc")
        tip = git(self.repo, "rev-parse", "HEAD")
        write(os.path.join(rules_dir, "kept.md"), "new kept\n")
        write(os.path.join(rules_dir, "added.md"), "added\n")
        git(self.repo, "rm", "-q", "docs/rules/gone.md")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "F2: new rules")
        rules = git(self.repo, "rev-parse", "HEAD")
        tree = os.path.join(self.root, "out", "tree")
        screen_driver.snapshot(self.repo, base, tip, "", tree, "u1",
                               rules=rules)
        self.assertEqual(
            git(tree, "ls-tree", "-r", "HEAD", "--", "docs/rules"),
            git(self.repo, "ls-tree", "-r", rules, "--", "docs/rules"))
        self.assertEqual(read(os.path.join(tree, "docs", "rules",
                                           "kept.md")), "new kept\n")
        self.assertFalse(os.path.exists(os.path.join(tree, "docs", "rules",
                                                     "gone.md")))
        self.assert_tip_files_kept(tree, tip)
        diff = read(os.path.join(tree, ".screen", "diff-u1.patch"))
        self.assertIn("calc.py", diff)
        self.assertNotIn("docs/rules", diff)

    def test_a_branch_name_is_pinned_to_its_commit(self):
        rules = self.commit_rules()
        git(self.repo, "branch", "rulesbr", rules)
        tree = os.path.join(self.root, "out", "tree")
        snap = screen_driver.snapshot(self.repo, self.base, self.tip, "",
                                      tree, "u1", rules="rulesbr")
        self.assertEqual(snap.rules, rules)

    def test_a_rules_value_that_is_an_option_is_no_option(self):
        tree = os.path.join(self.root, "out", "tree")
        with self.assertRaises(screen_driver.SnapshotError):
            screen_driver.snapshot(self.repo, self.base, self.tip, "", tree,
                                   "u1", rules="--help")

    def test_no_rules_leave_the_tree_as_it_was(self):
        self.commit_rules()
        tree, _ = self.snap()
        self.assertFalse(os.path.exists(os.path.join(tree, "docs", "rules")))

    def test_the_source_checkout_is_never_moved(self):
        head = git(self.repo, "symbolic-ref", "HEAD")
        self.snap("cand/s01.patch")
        self.assertEqual(git(self.repo, "symbolic-ref", "HEAD"), head)
        self.assertEqual(git(self.repo, "status", "--porcelain"), "")

    def test_the_diff_starts_at_the_merge_base(self):
        # BASE on a side branch: the diff is merge-base(BASE, TIP)..TIP.
        git(self.repo, "checkout", "-q", "-b", "side", self.base)
        write(os.path.join(self.repo, "side.txt"), "side\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "side")
        side = git(self.repo, "rev-parse", "HEAD")
        git(self.repo, "checkout", "-q", "main")
        tree = os.path.join(self.root, "out", "tree")
        snap = screen_driver.snapshot(self.repo, side, self.tip, "", tree,
                                      "u1")
        self.assertEqual(snap.base, self.base)
        self.assertNotIn("side.txt",
                         read(os.path.join(tree, ".screen",
                                           "diff-u1.patch")))

    def assert_no_file_holds_the_key(self, tree):
        for root, dirs, files in os.walk(tree):
            dirs[:] = [d for d in dirs if d != ".git"]
            for name in files:
                with open(os.path.join(root, name), "rb") as f:
                    self.assertNotIn(b"the key", f.read(),
                                     os.path.join(root, name))

    def test_a_repo_given_as_a_subdirectory_builds_the_whole_tree(self):
        # --repo may name a directory inside the checkout; the tree, its
        # ledger and its diff are still the whole repository's.
        tree = os.path.join(self.root, "out", "tree")
        screen_driver.snapshot(os.path.join(self.repo, "docs"), self.base,
                               self.tip, "", tree, "u1")
        self.assertEqual(read(os.path.join(tree, "calc.py")),
                         "def under(a, b):\n    return a < b\n")
        self.assert_no_file_holds_the_key(tree)
        self.assertIn("+    return a < b",
                      read(os.path.join(tree, ".screen", "diff-u1.patch")))

    def test_a_repo_given_as_a_subdirectory_still_takes_the_mutant(self):
        # git apply run below the top takes a traditional diff's paths as
        # relative to the current directory (apply.c, prefix_patch;
        # git-apply(1) does not document it), so this one would name
        # docs/calc.py, which TIP has not, and the unit would not build.
        tree = os.path.join(self.root, "out", "tree")
        screen_driver.snapshot(os.path.join(self.repo, "docs"), self.base,
                               self.tip,
                               os.path.join(self.corpus, "cand", "s01.patch"),
                               tree, "u1")
        self.assertEqual(read(os.path.join(tree, "calc.py")),
                         "def under(a, b):\n    return a <= b\n")

    def test_a_patch_that_does_not_apply_raises(self):
        write(os.path.join(self.corpus, "cand", "bad.patch"),
              "--- a/calc.py\n+++ b/calc.py\n@@ -1,1 +1,1 @@\n"
              "-no such line\n+other\n")
        with self.assertRaises(screen_driver.SnapshotError):
            self.snap("cand/bad.patch")


class PromptTest(unittest.TestCase):

    def test_the_prompt_points_at_the_tree_and_its_screen_files(self):
        text = screen_driver.unit_prompt(TEMPLATE, "/snap/tree", "s01",
                                         "a" * 40, "b" * 40)
        self.assertIn("BASE..TIP = aaaaaaaa..bbbbbbbb.", text)
        self.assertIn("Your lane is /snap/tree.", text)
        self.assertNotIn("lane-14", text)
        self.assertIn("- the diff: /snap/tree/.screen/diff-s01.patch", text)
        self.assertIn("/snap/tree/.screen/messages-s01.txt", text)
        self.assertNotIn("Run git.", text)
        self.assertIn("Do not use webfetch or websearch.", text)
        self.assertTrue(text.endswith("Then answer.\n"))

    def test_the_prompt_asks_for_a_review_not_a_verdict(self):
        # The review grammar has no verdict: a model told to write one
        # writes VERDICT and is refused, a miss on a positive (F903).
        text = screen_driver.unit_prompt(TEMPLATE, "/snap/tree", "s01",
                                         "a" * 40, "b" * 40)
        self.assertNotIn("verdict", text.lower())
        self.assertIn("write your review (findings, remarks or none)", text)


class FakeLauncher:
    """Writes a worker answer for each launched unit, as foreman would."""

    def __init__(self, answers):
        self.answers = answers
        self.calls = []
        self.trees_seen = False
        self.snapshot_seen = False

    def __call__(self, unit, tree, out, prompt):
        self.calls.append((unit, tree, read(prompt)))
        self.trees_seen = os.path.isdir(tree)
        self.snapshot_seen |= os.path.exists(os.path.join(out,
                                                          "snapshot.txt"))
        kind, text = self.answers[unit]
        if kind == "nolaunch":
            write(os.path.join(out, "launch.log"), text)
            return False
        if kind == "answer":
            write(os.path.join(out, "worker.out"), text)
            write(os.path.join(out, "worker.jsonl"),
                  '{"path": "%s/calc.py"}\n{"path": "/home/russ/x"}\n'
                  '{"path": "%s/../up.txt"}\n' % (tree, tree))
            write(os.path.join(out, "run.log"), "ok\n")
        elif kind == "quoted":
            # An answer whose summary quotes a refused command verbatim.
            write(os.path.join(out, "worker.out"), "none\n")
            write(os.path.join(out, "summary.md"),
                  "denied: `bazel test` (foreman: not starting)\n")
        else:
            write(os.path.join(out, "run.log"), text)
        return True


class RulesRunTest(Fixture):

    def run_with_corpus(self, tsv):
        write(os.path.join(self.corpus, "CORPUS.tsv"), tsv)
        launcher = FakeLauncher({"k01": ("answer", "none\n")})
        screen_driver.run(
            repo=self.repo, corpus=self.corpus,
            narrow_map=os.path.join(self.corpus, "narrow", "map.tsv"),
            runs=self.runs, trees=os.path.join(self.root, "trees"),
            tag="t1", units=["k01"], launch=launcher, guards=(),
            log=lambda line: None)
        return read(os.path.join(self.runs, "t1", "k01", "snapshot.txt"))

    def test_the_record_names_the_rules_commit(self):
        rules = self.commit_rules()
        record = self.run_with_corpus(
            "id\tlabel\tkey\tbase\ttip\tpatch\tsource\trules\n"
            f"k01\tMERGE\tk\t{self.base}\t{self.tip}\t\tsurvival\t"
            f"{rules}\n")
        self.assertIn(f"rules\t{rules}\n", record)

    def test_the_record_names_a_branch_by_its_sha(self):
        rules = self.commit_rules()
        git(self.repo, "branch", "rulesbr", rules)
        record = self.run_with_corpus(
            "id\tlabel\tkey\tbase\ttip\tpatch\tsource\trules\n"
            f"k01\tMERGE\tk\t{self.base}\t{self.tip}\t\tsurvival\t"
            "rulesbr\n")
        self.assertIn(f"rules\t{rules}\n", record)

    def test_an_older_pending_record_still_finishes(self):
        # A chain's state file keeps the pending record an older driver
        # wrote, which has no "rules" key.
        out = os.path.join(self.runs, "t1", "k01")
        write(os.path.join(out, "worker.out"), "none\n")
        pending = {"unit": "k01", "out": out,
                   "tree": os.path.join(self.root, "tree"),
                   "prompt": os.path.join(out, "prompt.md"),
                   "base": self.base, "tip": self.tip, "patch": "",
                   "snapshot": self.tip, "ledger": "truncated"}
        self.assertIsNone(screen_driver._finish(pending, True,
                                                lambda line: None))
        self.assertIn("rules\t\n", read(os.path.join(out, "snapshot.txt")))

    def test_a_corpus_without_the_column_runs_as_before(self):
        record = self.run_with_corpus(
            "id\tlabel\tkey\tbase\ttip\tpatch\tsource\n"
            f"k01\tMERGE\tk\t{self.base}\t{self.tip}\t\tsurvival\n")
        self.assertIn("rules\t\n", record)


class RunTest(Fixture):

    def run_driver(self, launcher, units, guards=()):
        return screen_driver.run(
            repo=self.repo, corpus=self.corpus,
            narrow_map=os.path.join(self.corpus, "narrow", "map.tsv"),
            runs=self.runs, trees=os.path.join(self.root, "trees"),
            tag="t1", units=units, launch=launcher, guards=guards,
            log=lambda line: None)

    def test_each_unit_runs_on_its_own_snapshot(self):
        launcher = FakeLauncher({"s01": ("answer", "none\n"),
                                 "k01": ("answer", "none\n")})
        self.run_driver(launcher, ["s01", "k01"])
        self.assertEqual([c[0] for c in launcher.calls], ["s01", "k01"])
        s01_tree = launcher.calls[0][1]
        self.assertEqual(os.path.dirname(s01_tree),
                         os.path.join(self.root, "trees"))
        self.assertIn(f"Your lane is {s01_tree}.", launcher.calls[0][2])

    def test_no_tree_lies_under_the_runs(self):
        # A tree beside the runs would let the worker read a twin's
        # answer, or the unit's own patch line, one directory up.
        launcher = FakeLauncher({"s01": ("answer", "none\n")})
        self.run_driver(launcher, ["s01"])
        tree = os.path.realpath(launcher.calls[0][1])
        self.assertFalse(tree.startswith(os.path.realpath(self.runs)
                                         + os.sep))

    def test_each_tree_is_private_and_unguessable(self):
        # Twins of one TIP run side by side in TREES. A worker runs as the
        # same user, so the mode keeps out only other users; the name,
        # which nobody can predict, keeps a worker that can list TREES
        # from finding its twin's tree by name (F819).
        seen = {}

        def launch(unit, tree, out, prompt):
            seen[unit] = (tree, os.stat(tree).st_mode & 0o777)
            write(os.path.join(out, "worker.out"), "none\n")
            return True

        self.run_driver(launch, ["s01"])
        tree, mode = seen["s01"]
        self.assertTrue(os.path.basename(tree).startswith("t1-s01-"))
        self.assertNotEqual(os.path.basename(tree), "t1-s01-")
        self.assertEqual(mode, 0o700)

    def test_the_snapshot_record_is_written_after_the_launch(self):
        launcher = FakeLauncher({"s01": ("answer", "none\n")})
        self.run_driver(launcher, ["s01"])
        self.assertFalse(launcher.snapshot_seen)
        self.assertIn("cand/s01.patch", read(os.path.join(
            self.runs, "t1", "s01", "snapshot.txt")))

    def test_the_tree_is_removed_once_the_unit_ends(self):
        launcher = FakeLauncher({"s01": ("answer", "none\n")})
        self.run_driver(launcher, ["s01"])
        self.assertTrue(launcher.trees_seen)
        out = os.path.join(self.runs, "t1", "s01")
        self.assertFalse(os.path.exists(launcher.calls[0][1]))
        self.assertEqual(read(os.path.join(out, "worker.out")),
                         "none\n")

    def test_the_unit_keeps_its_tip_and_the_audit(self):
        launcher = FakeLauncher({"s01": ("answer", "none\n")})
        self.run_driver(launcher, ["s01"])
        out = os.path.join(self.runs, "t1", "s01")
        self.assertEqual(read(os.path.join(out, "ledger-state.txt")),
                         "ledger=truncated\n")
        up = os.path.join(self.root, "trees", "up.txt")
        self.assertEqual(
            set(read(os.path.join(out, "outside-lane.txt")).splitlines()),
            {'"/home/russ/x"', f'"{up}"'})
        self.assertIn(self.base, read(os.path.join(out, "snapshot.txt")))

    def test_the_audit_lists_both_shapes_of_the_review_records(self):
        out = os.path.join(self.root, "audit")
        write(os.path.join(out, "worker.jsonl"),
              '{"read": "docs/plan/review-findings/F1/rev-1.tsv"}\n'
              '{"read": "docs/plan/review-findings.tsv"}\n')
        screen_driver.audit(out, os.path.join(self.root, "tree"), "truncated")
        self.assertEqual(
            read(os.path.join(out, "records-read.txt")).splitlines(),
            ['"docs/plan/review-findings.tsv"',
             '"docs/plan/review-findings/F1/rev-1.tsv"'])

    def test_a_claimed_unit_is_not_run_again(self):
        os.makedirs(os.path.join(self.runs, "t1", "s01"))
        launcher = FakeLauncher({"k01": ("answer", "none\n")})
        self.run_driver(launcher, ["s01", "k01"])
        self.assertEqual([c[0] for c in launcher.calls], ["k01"])

    def test_a_quota_refusal_is_set_aside_and_stops_the_run(self):
        launcher = FakeLauncher({
            "s01": ("refused", "provider.quota: usage limit reached\n"),
            "k01": ("answer", "none\n")})
        result = self.run_driver(launcher, ["s01", "k01"])
        self.assertEqual([c[0] for c in launcher.calls], ["s01"])
        self.assertTrue(os.path.isdir(os.path.join(
            self.runs, "t1", "s01.quota-fail-1")))
        self.assertFalse(os.path.exists(os.path.join(self.runs, "t1",
                                                     "s01")))
        self.assertFalse(os.path.exists(os.path.join(
            self.runs, "t1", "s01.quota-fail-1", "tree")))
        self.assertEqual(result, "quota")

    def test_a_launch_that_never_started_is_set_aside_and_stops(self):
        launcher = FakeLauncher({
            "s01": ("nolaunch", "foreman: error: bad flag\n"),
            "k01": ("answer", "none\n")})
        result = self.run_driver(launcher, ["s01", "k01"])
        self.assertEqual([c[0] for c in launcher.calls], ["s01"])
        self.assertEqual(result, "launch")
        self.assertTrue(os.path.isdir(os.path.join(
            self.runs, "t1", "s01.launch-fail-1")))
        self.assertFalse(os.path.exists(os.path.join(self.runs, "t1",
                                                     "s01")))

    def test_an_answer_quoting_a_refusal_is_an_answer(self):
        launcher = FakeLauncher({"s01": ("quoted", "")})
        result = self.run_driver(launcher, ["s01"])
        self.assertEqual(result, "done")
        self.assertTrue(os.path.isdir(os.path.join(self.runs, "t1",
                                                   "s01")))

    def test_a_second_quota_refusal_takes_the_next_number(self):
        os.makedirs(os.path.join(self.runs, "t1", "s01.quota-fail-1"))
        launcher = FakeLauncher({
            "s01": ("refused", "foreman: not starting\n")})
        self.run_driver(launcher, ["s01"])
        self.assertTrue(os.path.isdir(os.path.join(
            self.runs, "t1", "s01.quota-fail-2")))

    def test_a_guard_that_says_stop_stops_before_the_launch(self):
        launcher = FakeLauncher({"s01": ("answer", "none\n")})
        result = self.run_driver(launcher, ["s01"],
                                 guards=[lambda unit: "pool spent"])
        self.assertEqual(launcher.calls, [])
        self.assertFalse(os.path.exists(os.path.join(self.runs, "t1",
                                                     "s01")))
        self.assertEqual(result, "guard")

    def test_a_unit_without_a_slice_is_skipped_and_released(self):
        write(os.path.join(self.corpus, "narrow", "map.tsv"),
              "k01\tcorrectness\n")
        launcher = FakeLauncher({"k01": ("answer", "none\n")})
        self.run_driver(launcher, ["s01", "k01"])
        self.assertEqual([c[0] for c in launcher.calls], ["k01"])
        self.assertFalse(os.path.exists(os.path.join(self.runs, "t1",
                                                     "s01")))

    def test_a_crashed_runs_tree_is_swept_once_the_unit_is_claimed(self):
        trees = os.path.join(self.root, "trees")
        os.makedirs(os.path.join(trees, "t1-s01-abcd_123"))
        os.makedirs(os.path.join(trees, "t1-s01-x-abcd_123"))  # another tag
        self.run_driver(FakeLauncher({"s01": ("answer", "none\n")}),
                        ["s01"])
        self.assertEqual(os.listdir(trees), ["t1-s01-x-abcd_123"])

    def test_a_failed_snapshot_leaves_no_tree(self):
        write(os.path.join(self.corpus, "cand", "s01.patch"),
              "--- a/calc.py\n+++ b/calc.py\n@@ -1,1 +1,1 @@\n"
              "-no such line\n+other\n")
        self.run_driver(FakeLauncher({}), ["s01"])
        trees = os.path.join(self.root, "trees")
        self.assertEqual(os.listdir(trees) if os.path.isdir(trees) else [],
                         [])

    def test_a_patch_that_fails_releases_the_unit(self):
        write(os.path.join(self.corpus, "cand", "s01.patch"),
              "--- a/calc.py\n+++ b/calc.py\n@@ -1,1 +1,1 @@\n"
              "-no such line\n+other\n")
        launcher = FakeLauncher({"k01": ("answer", "none\n")})
        self.run_driver(launcher, ["s01", "k01"])
        self.assertEqual([c[0] for c in launcher.calls], ["k01"])
        self.assertFalse(os.path.exists(os.path.join(self.runs, "t1",
                                                     "s01")))


class GuardTest(unittest.TestCase):

    def test_minimax_stops_at_its_week_line(self):
        guard = screen_driver.minimax_guard(
            lambda: "week   95.0% used  resets x\n", stop_pct=95)
        self.assertIn("MiniMax week 95.0%", guard("s01"))

    def test_minimax_runs_under_its_week_line(self):
        guard = screen_driver.minimax_guard(
            lambda: "week   94.9% used  resets x\n", stop_pct=95)
        self.assertIsNone(guard("s01"))

    def test_an_unreadable_meter_stops(self):
        guard = screen_driver.minimax_guard(lambda: "", stop_pct=95)
        self.assertIn("unreadable", guard("s01"))

    def test_a_percent_guard_past_its_line_stops(self):
        guard = screen_driver.percent_guard(
            "Plus five-hour", lambda: "five-hour  70.1% used\n",
            "five-hour", 70, inclusive=False)
        self.assertIn("Plus five-hour 70.1%", guard("s01"))

    def test_an_exclusive_percent_guard_runs_at_its_line(self):
        guard = screen_driver.percent_guard(
            "Plus five-hour", lambda: "five-hour  70.0% used\n",
            "five-hour", 70, inclusive=False)
        self.assertIsNone(guard("s01"))

    # `model_chain.py show` lines (cmd_show, describe_mark), 2026-11-09.
    SHOW = (
        "review:\n"
        "  1. nvidia/z-ai/glm-5.3-flash [free] exhausted "
        "nvidia/z-ai/glm-5.3-flash until 2026-11-09T21:30:52Z "
        "(rate limited (HTTP 429))\n"
        "  2. opencode/glm-5.3-flash-free [free] exhausted opencode until "
        "2026-11-10T00:00:00Z (free usage cap)\n"
        "  3. yubaba/qwen3.8-27b#medium [free] available\n")

    def exhausted(self, entry):
        return screen_driver.exhausted_guard(lambda: self.SHOW,
                                             entry)("s01")

    def test_an_exhausted_entry_stops(self):
        self.assertIn("marked exhausted",
                      self.exhausted("nvidia/z-ai/glm-5.3-flash"))

    def test_an_entry_of_an_exhausted_provider_stops(self):
        self.assertIsNotNone(self.exhausted("opencode/other-free"))

    def test_an_exhausted_entry_stops_at_any_effort(self):
        self.assertIsNotNone(self.exhausted("nvidia/z-ai/glm-5.3-flash#high"))

    def test_an_available_entry_runs(self):
        self.assertIsNone(self.exhausted("yubaba/qwen3.8-27b#medium"))

    def test_gemini_reads_padded_cells(self):
        usage = " Gemini Models \t Five Hour window \t 39% \n"
        self.assertIn("39.0% left",
                      screen_driver.gemini_guard(lambda: usage, 40)("s01"))

    def test_a_gemini_cell_that_is_no_number_is_unreadable(self):
        usage = "Gemini Models\tFive Hour window\tn/a\n"
        self.assertIn("unreadable",
                      screen_driver.gemini_guard(lambda: usage, 40)("s01"))

    def test_gemini_stops_under_its_five_hour_line(self):
        usage = "Gemini Models\tFive Hour window\t39%\n"
        self.assertIn("39.0% left",
                      screen_driver.gemini_guard(lambda: usage, 40)("s01"))
        usage = "Gemini Models\tFive Hour window\t40%\n"
        self.assertIsNone(screen_driver.gemini_guard(lambda: usage,
                                                     40)("s01"))

    def balance_guard(self, balances, start=None):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        start_file = os.path.join(d.name, "start")
        if start is not None:
            write(start_file, f"{start}\n")
        readings = iter(balances)
        return (screen_driver.deepseek_guard(lambda: next(readings),
                                             start_file, cap=5),
                start_file)

    def test_the_first_balance_starts_the_batch(self):
        guard, start_file = self.balance_guard(["9.0000\n"])
        self.assertIsNone(guard("s01"))
        self.assertEqual(read(start_file), "9.0000\n")

    def test_the_balance_stops_at_its_cap(self):
        guard, _ = self.balance_guard(["4.0000\n"], start=9)
        self.assertIn("cap $5", guard("s01"))

    def test_the_balance_stops_under_its_floor(self):
        guard, _ = self.balance_guard(["0.4900\n"], start=0.6)
        self.assertIsNotNone(guard("s01"))

    def test_an_unreadable_balance_stops(self):
        guard, _ = self.balance_guard([""], start=9)
        self.assertIn("unreadable", guard("s01"))

    def max_guard(self, week, ceiling, start=None):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        start_file = os.path.join(d.name, "max.start")
        if start is not None:
            write(start_file, f"{start}\n")
        usage = f"Current week (all models)\n  {week}% used\n"
        return screen_driver.max_guard(
            lambda: usage, lambda: f"meter ceiling {ceiling}\n",
            start_file, share=8.4)

    def test_max_runs_within_its_share_and_ceiling(self):
        self.assertIsNone(self.max_guard(50, 90)("s01"))

    def test_max_stops_once_its_share_is_used(self):
        self.assertIn("share 8.4", self.max_guard(58.4, 90, start=50)("s01"))

    def test_max_stops_at_the_account_ceiling(self):
        self.assertIn("ceiling 90", self.max_guard(90, 90, start=89)("s01"))


class ArgsTest(unittest.TestCase):

    BASE = ["nvidia/m", "t1", "--repo", "r", "--corpus", "c",
            "--narrow-map", "c/narrow/map.tsv", "--runs", "runs",
            "--trees", "trees"]

    def test_relative_paths_are_made_absolute(self):
        # bazel run starts the binary in its runfiles tree, not the
        # caller's directory, so a relative path must be resolved first.
        args = screen_driver.parse_args(self.BASE, {"HOME": "/work"},
                                        cwd="/work")
        self.assertEqual((args.repo, args.corpus, args.narrow_map,
                          args.runs, args.trees),
                         ("/work/r", "/work/c", "/work/c/narrow/map.tsv",
                          "/work/runs", "/work/trees"))

    def test_bazel_runs_from_the_callers_directory(self):
        args = screen_driver.parse_args(
            self.BASE,
            {"BUILD_WORKING_DIRECTORY": "/caller", "HOME": "/caller"},
            cwd="/rf")
        self.assertEqual(args.corpus, "/caller/c")

    def test_a_chain_needs_keys(self):
        self.assert_refused(self.BASE + ["--chain"], {"HOME": "/w"}, "/w",
                            "--chain needs --keys")
        args = screen_driver.parse_args(
            self.BASE + ["--chain", "--keys", "k.tsv"], {"HOME": "/w"},
            cwd="/w")
        self.assertEqual(args.keys, "/w/k.tsv")

    def test_a_resume_reads_the_chains_start(self):
        # The resume runs as foreman's wake command: no Bazel, another
        # directory, its own arguments after the state file.
        with tempfile.TemporaryDirectory() as d:
            state = os.path.join(d, "t1.chain.json")
            env = {"BUILD_WORKING_DIRECTORY": "/caller", "PATH": "/bin",
                   "HOME": "/caller"}
            screen_driver.start_chain(state, self.BASE, "/rf", env)
            argv, environ, cwd = screen_driver.load_chain(state)
            args = screen_driver.parse_args(argv, environ, cwd=cwd)
            self.assertEqual(args.corpus, "/caller/c")
            self.assertNotIn("PATH", environ)

    def test_a_new_start_keeps_the_unit_in_flight(self):
        with tempfile.TemporaryDirectory() as d:
            state = os.path.join(d, "t1.chain.json")
            screen_driver.start_chain(state, self.BASE, "/a", {})
            with open(state, encoding="utf-8") as f:
                saved = json.load(f)
            saved["pending"] = {"unit": "s01"}
            with open(state, "w", encoding="utf-8") as f:
                json.dump(saved, f)
            screen_driver.start_chain(state, self.BASE + ["s01"], "/b", {})
            argv, _, cwd = screen_driver.load_chain(state)
            self.assertEqual((argv, cwd), (self.BASE, "/a"))
            screen_driver.start_chain(state, self.BASE + ["k01"], "/b", {})
            self.assertEqual(screen_driver.load_chain(state)[0], self.BASE)

    def test_trees_inside_the_runs_are_refused(self):
        self.assert_refused(self.BASE[:-1] + ["runs/trees"],
                            {"HOME": "/work"}, "/work",
                            "--trees must lie outside --runs")

    def test_trees_linked_into_the_runs_are_refused(self):
        with tempfile.TemporaryDirectory() as work:
            os.makedirs(os.path.join(work, "runs", "trees"))
            os.symlink(os.path.join(work, "runs", "trees"),
                       os.path.join(work, "link"))
            self.assert_refused(self.BASE[:-1] + ["link"], {"HOME": work},
                                work, "--trees must lie outside --runs")

    def assert_refused(self, argv, environ, cwd, message):
        # Every refusal exits 2, so only the message names the check.
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            with self.assertRaises(SystemExit) as raised:
                screen_driver.parse_args(argv, environ, cwd=cwd)
        self.assertEqual(raised.exception.code, 2)
        self.assertIn(message, err.getvalue())

    def assert_trees_refused(self, trees, home):
        self.assert_refused(self.BASE[:-1] + [trees], {"HOME": home},
                            "/home/user", "--trees must lie below HOME")

    def test_trees_outside_home_are_refused(self):
        for trees in ("/var/tmp/trees", "/home/user-other/trees",
                      "/home/user", "/home/user/../trees"):
            with self.subTest(trees=trees):
                self.assert_trees_refused(trees, "/home/user")

    def test_trees_linked_outside_home_are_refused(self):
        with tempfile.TemporaryDirectory() as d:
            home = os.path.join(d, "home")
            outside = os.path.join(d, "outside")
            os.makedirs(home)
            os.makedirs(outside)
            os.symlink(outside, os.path.join(home, "link"))
            self.assert_trees_refused(os.path.join(home, "link", "trees"), home)

    def test_trees_inside_home_are_accepted(self):
        args = screen_driver.parse_args(
            self.BASE, {"HOME": "/home/user"}, cwd="/home/user")
        self.assertEqual(args.trees, "/home/user/trees")

    def test_default_trees_are_inside_home(self):
        args = screen_driver.parse_args(
            self.BASE[:-2], {"HOME": "/home/user"}, cwd="/work")
        self.assertEqual(args.trees, "/home/user/.cache/dcfs/screen-trees")

    def test_a_linked_home_is_resolved_before_comparing(self):
        with tempfile.TemporaryDirectory() as d:
            home = os.path.join(d, "home")
            os.makedirs(home)
            link = os.path.join(d, "link")
            os.symlink(home, link)
            args = screen_driver.parse_args(
                self.BASE[:-1] + [os.path.join(home, "trees")],
                {"HOME": link}, cwd=home)
            self.assertEqual(args.trees, os.path.join(home, "trees"))

    def test_home_must_be_set_to_an_absolute_nonroot_directory(self):
        for env in ({}, {"HOME": ""}, {"HOME": "relative"}, {"HOME": "/"}):
            with self.subTest(env=env):
                err = io.StringIO()
                with contextlib.redirect_stderr(err):
                    with self.assertRaises(SystemExit) as raised:
                        screen_driver.parse_args(self.BASE, env, cwd="/work")
                self.assertEqual(raised.exception.code, 2)
                self.assertIn("HOME must be an absolute nonroot directory",
                              err.getvalue())

    def test_a_max_entry_needs_its_ceiling_reader(self):
        self.assert_refused(["max/m"] + self.BASE[1:], {"HOME": "/work"},
                            "/work", "a max/ entry needs --max-line")


FAKE_FOREMAN = """import os, sys
with open(os.path.join(os.path.dirname(__file__), "args"), "w",
          encoding="utf-8") as f:
    f.write("\\n".join(sys.argv[1:]))
print(f"foreman: launched {os.getpid()}; results x")
"""
BROKEN_FOREMAN = """import sys
sys.exit("foreman: error: --lane-sandbox on needs a launcher")
"""


class AnsweredTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)

    def answered(self, text):
        write(os.path.join(self.dir.name, "worker.out"), text)
        return screen_driver.answered(self.dir.name)

    def test_a_review_in_the_findings_grammar_is_an_answer(self):
        # A review has no VERDICT line: findings, remarks or "none" (F903).
        for text in ("none\n", "a.py:3 | no timeout | add one\n",
                     "remark | a.py:3 | a long name\n"):
            with self.subTest(text=text):
                self.assertTrue(self.answered(text))

    def test_a_graded_review_is_an_answer(self):
        # The scorer refuses it, and a re-run would not change the model.
        self.assertTrue(self.answered("none\nshould | a.py:3 | x\n"))

    def test_text_the_grammar_does_not_read_is_no_answer(self):
        self.assertFalse(self.answered("Error: the provider closed\n"))


class LauncherTest(unittest.TestCase):

    def launch(self, entry, foreman=FAKE_FOREMAN):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        write(os.path.join(d.name, "tools", "agents", "foreman.py"),
              foreman)
        out = os.path.join(d.name, "out")
        os.makedirs(out)
        args_file = os.path.join(d.name, "tools", "agents", "args")
        launch = screen_driver.foreman_launcher(d.name, entry, "t1",
                                                ["--model", entry])
        self.started = launch("s01", "/snap/tree", out,
                              os.path.join(out, "prompt.md"))
        if not os.path.exists(args_file):
            return None, read(os.path.join(out, "launch.log"))
        return read(args_file).split("\n"), read(os.path.join(out,
                                                              "launch.log"))

    def test_foreman_reviews_the_tree_read_only_and_detached(self):
        args, launch_log = self.launch("nvidia/m")
        self.assertEqual(args[:2], ["knuth-t1-s01", "/snap/tree"])
        self.assertTrue(args[2].endswith("/out/prompt.md"))
        for flag in ("--single", "--read-only", "--detach"):
            self.assertIn(flag, args)
        self.assertEqual(args[args.index("--model") + 1], "nvidia/m")
        self.assertEqual(args[args.index("--wake-cmd") + 1], "/bin/true")
        self.assertNotIn("--min-weekly-pct", args)
        self.assertIn("launched", launch_log)

    def test_the_screen_pins_the_model_it_screens(self):
        # F1029: a screen measures one named model, so it is a pin.
        args, _ = self.launch("max/claude-haiku-5-5")
        self.assertEqual(args[args.index("--pin-model") + 1],
                         "screen of max/claude-haiku-5-5")

    def test_a_foreman_that_launched_nothing_says_so(self):
        _, launch_log = self.launch("nvidia/m", BROKEN_FOREMAN)
        self.assertFalse(self.started)
        self.assertIn("needs a launcher", launch_log)

    def test_a_launch_says_it_started(self):
        self.launch("nvidia/m")
        self.assertTrue(self.started)

    def test_agy_turns_foremans_weekly_guard_off(self):
        args, _ = self.launch("agy/gemini-x")
        self.assertEqual(args[args.index("--min-weekly-pct") + 1], "0")


def _read(path):
    try:
        return read(path)
    except FileNotFoundError:
        return ""


class ChainLauncherTest(unittest.TestCase):

    WAKE = ["python3", "-I", "/x/screen_driver.py", "--resume", "/s.json"]

    def launch(self, foreman, waiting=(), entry="yubaba/q", pools=None,
               pools_text=None):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        write(os.path.join(d.name, "tools", "agents", "foreman.py"), foreman)
        out = os.path.join(d.name, "out")
        os.makedirs(out)
        self.deferred = os.path.join(d.name, "deferred")
        for n, other in enumerate(waiting):
            screen_driver.deferred_launch.defer(
                self.deferred, ["foreman.py", "style"], "/", [other],
                "pool is at its concurrency limit", [], 100 + n,
                entry_gone=lambda e: False)
        launch = screen_driver.chain_launcher(
            d.name, entry, "t1", ["--model", entry], self.WAKE,
            deferred_dir=self.deferred)
        env = {}
        if pools is not None:
            # admission's pools file, as chain_launcher reads it.
            env["DCFS_POOLS"] = os.path.join(d.name, "pools.toml")
            write(env["DCFS_POOLS"], "".join(
                '[[pool]]\nname = "%s"\nkind = "weekly"\nroutes = %s\n' % (
                    pool["name"], json.dumps(pool["routes"]))
                for pool in pools))
        if pools_text is not None:
            # A pools file of `pools_text`; "" names a file that is missing.
            env["DCFS_POOLS"] = os.path.join(d.name, "pools.toml")
            if pools_text:
                write(env["DCFS_POOLS"], pools_text)
        with mock.patch.dict(os.environ, env):
            how = launch("s01", "/snap/tree", out,
                         os.path.join(out, "prompt.md"))
        args = _read(os.path.join(d.name, "tools", "agents", "args"))
        return how, args.split("\n")

    def test_a_launch_waits_behind_the_pools_deferred_launches(self):
        # A style pass deferred on the pool came first; the unit queues
        # behind it rather than taking the slot when it frees between
        # sweeps (Main msg 589: "style passes keep priority by arriving
        # first").
        how, args = self.launch(FAKE_FOREMAN, waiting=["yubaba/s#medium"])
        self.assertEqual(how, "deferred")
        self.assertEqual(args, [""])  # foreman never ran
        records = screen_driver.deferred_launch.load(self.deferred)
        self.assertEqual(len(records), 2)
        mine = records[-1]
        self.assertEqual(mine["pools"], ["yubaba"])
        self.assertEqual(mine["notify"], self.WAKE)
        self.assertIn("knuth-t1-s01", mine["argv"])
        self.assertNotIn("--detach", mine["argv"])  # the sweep adds it
        self.assertEqual(mine["argv"][mine["argv"].index("--wake-cmd") + 1],
                         " ".join(self.WAKE))

    def test_a_unit_waiting_for_a_reset_is_deferred_without_foreman(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        write(os.path.join(d.name, "tools", "agents", "foreman.py"),
              FAKE_FOREMAN)
        out = os.path.join(d.name, "out")
        os.makedirs(out)
        deferred = os.path.join(d.name, "deferred")
        launch = screen_driver.chain_launcher(
            d.name, "yubaba/q", "t1", [], self.WAKE, deferred_dir=deferred)
        how = launch("s01", "/t", out, os.path.join(out, "prompt.md"),
                     defer="daily limit: neurons")
        self.assertEqual(how, "deferred")
        self.assertFalse(os.path.exists(
            os.path.join(d.name, "tools", "agents", "args")))
        records = screen_driver.deferred_launch.load(deferred)
        self.assertEqual([r["reason"] for r in records],
                         ["daily limit: neurons"])

    def test_a_deferred_unit_keeps_its_step_and_parent(self):
        # A row-scoped outage claim ranks the record by its step and
        # --parent (admission_policy.run_work_claims); the argv's
        # positional step is found there only by foreman's own parser.
        record = self.held(None)
        self.assertEqual((record["step"], record["parent"]),
                         ("knuth-t1-s01", "F158"))

    def held(self, until):
        """The record of a unit held until `until`."""
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        out = os.path.join(d.name, "out")
        os.makedirs(out)
        deferred = os.path.join(d.name, "deferred")
        launch = screen_driver.chain_launcher(
            d.name, "yubaba/q", "t1", [], self.WAKE, deferred_dir=deferred)
        self.assertEqual(launch("s01", "/t", out, os.path.join(
            out, "prompt.md"), defer="daily limit: neurons", until=until),
            "deferred")
        [record] = screen_driver.deferred_launch.load(deferred)
        return record

    def test_a_unit_held_until_a_reset_is_queued_from_it(self):
        # F971 (Main 519): a held screen is queued work like any other, so
        # its record says when its hold ends; the sweep does not try it
        # before, and the idle-pool event sees it from then.
        record = self.held("2026-11-16T00:00:00Z")
        self.assertEqual(record["not_before"], datetime.datetime(
            2026, 11, 16, tzinfo=datetime.timezone.utc).timestamp())
        self.assertEqual(record["entries"], ["yubaba/q"])
        self.assertEqual(record["notify"], self.WAKE)

    def test_a_unit_held_to_midnight_is_queued_from_the_next_one(self):
        before = time.time()
        record = self.held("next-utc-midnight")
        self.assertGreater(record["not_before"], before)
        self.assertLessEqual(record["not_before"], before + 86400 + 60)
        self.assertEqual(record["not_before"] % 86400, 0)

    def test_a_unit_behind_other_launches_has_no_hold_to_wait_for(self):
        how, _ = self.launch(FAKE_FOREMAN, waiting=["yubaba/s#medium"])
        self.assertEqual(how, "deferred")
        self.assertIsNone(
            screen_driver.deferred_launch.load(self.deferred)[-1][
                "not_before"])

    def test_another_pools_deferred_launches_do_not_hold_it(self):
        how, _ = self.launch(FAKE_FOREMAN, waiting=["nvidia/glm"])
        self.assertEqual(how, "started")

    # F974 (Main 451): the wait is keyed as the sweep keys its turns, on the
    # pools admission charges the entry to, not on the provider.
    AGY_POOLS = [
        {"name": "Gemini week", "kind": "weekly", "routes": ["agy/gemini"]},
        {"name": "agy Claude/GPT week", "kind": "weekly",
         "routes": ["agy/claude", "agy/gpt"]}]

    def test_a_launch_of_another_bucket_of_its_provider_does_not_hold_it(self):
        how, _ = self.launch(FAKE_FOREMAN, entry="agy/gemini-3.8-flash",
                             waiting=["agy/claude-opus-5-5-high"],
                             pools=self.AGY_POOLS)
        self.assertEqual(how, "started")

    def test_a_launch_of_its_bucket_holds_it(self):
        how, _ = self.launch(FAKE_FOREMAN, entry="agy/gemini-3.8-flash",
                             waiting=["agy/gemini-4-carbon-high"],
                             pools=self.AGY_POOLS)
        self.assertEqual(how, "deferred")

    def test_an_unreadable_pools_file_fails_the_launch(self):
        # Hamming (F974 3): without admission's pools the buckets are
        # unknown, and foreman's admission refuses the run anyway; the
        # launch fails, and nothing is deferred.
        for text in ("", '[[pool]]\nname = "g"\nroutes = "agy/gemini"\n'):
            with self.subTest(text=text):
                how, args = self.launch(
                    FAKE_FOREMAN, entry="agy/gemini-3.8-flash",
                    waiting=["agy/gemini-4-carbon-high"], pools_text=text)
                self.assertEqual(how, "failed")
                self.assertEqual(args, [""])  # foreman never ran
                self.assertEqual(
                    len(screen_driver.deferred_launch.load(self.deferred)), 1)

    def test_a_started_unit_is_not_waited_for(self):
        # FAKE_FOREMAN names its own pid, which has ended by now; a launcher
        # that waited would still return, so the test is the answer.
        how, args = self.launch(FAKE_FOREMAN)
        self.assertEqual(how, "started")
        self.assertEqual(args[args.index("--wake-cmd") + 1],
                         "python3 -I /x/screen_driver.py --resume /s.json")
        self.assertIn("--detach", args)

    def test_a_refused_launch_failed(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        write(os.path.join(d.name, "tools", "agents", "foreman.py"),
              BROKEN_FOREMAN)
        out = os.path.join(d.name, "out")
        os.makedirs(out)
        launch = screen_driver.chain_launcher(
            d.name, "yubaba/q", "t1", [], ["true"],
            deferred_dir=os.path.join(d.name, "deferred"))
        self.assertEqual(launch("s01", "/t", out, "/p"), "failed")


FULL = "pool Yubaba is at its concurrency limit: 1 running on yubaba, limit 1"
DEFERRAL = (f"foreman: admission: {FULL}; not starting.\n"
            f"foreman: deferred as dl-1794285622-e121f4: admission: {FULL}\n")


def append(path, text):
    with open(path, "a", encoding="utf-8") as f:
        f.write(text)


def foreman_wake(step, verdict):
    """Returns the message foreman.wake_orchestrator sends a wake command."""
    with tempfile.TemporaryDirectory() as d:
        got = os.path.join(d, "got")
        foreman.wake_orchestrator(
            [sys.executable, "-I", "-c",
             "import sys; open(sys.argv[1], 'w').write(sys.argv[2])", got],
            step, {"verdict": verdict, "summary": "/x/summary.md"})
        return read(got)


class ChainTest(Fixture):
    """--chain: one unit in flight; its end runs the driver again."""

    def setUp(self):
        super().setUp()
        self.state = os.path.join(self.runs, "t1.chain.json")
        self.launched = []
        self.how = "started"
        self.stops = []
        self.asked = 0
        self.logged = []
        self.meter = None
        self.readings = []
        self.release = None
        self.holds = []
        self.deferred = []
        self.untils = []

    def launch(self, unit, tree, out, prompt, defer=None, until=None):
        self.launched.append((unit, tree, out, os.path.isdir(tree),
                              os.path.exists(os.path.join(out,
                                                          "snapshot.txt"))))
        if defer:
            self.deferred.append((unit, defer, os.path.isfile(prompt)))
            self.untils.append(until)
            return "deferred"
        return self.how

    def read_meter(self):
        return self.readings.pop(0) if self.readings else None

    def stop_now(self):
        self.asked += 1
        return self.stops.pop(0) if self.stops else None

    def step(self, resume=False, units=("s01", "k01"),
             wake="knuth-t1-s01 finished: FIX; summary /x/summary.md"):
        return screen_driver.chain_step(
            state_path=self.state, resume=resume,
            wake=wake if resume else "", repo=self.repo,
            corpus=self.corpus,
            narrow_map=os.path.join(self.corpus, "narrow", "map.tsv"),
            runs=self.runs, trees=os.path.join(self.root, "trees"),
            tag="t1", units=list(units), launch=self.launch, guards=(),
            stop_now=self.stop_now, log=self.logged.append,
            meter=self.meter,
            release=self.release,
            hold=lambda why, until: self.holds.append((why, until)))

    def finish(self, unit, text="none\n"):
        out = os.path.join(self.runs, "t1", unit)
        append(os.path.join(out, "run.log"), "ok\n")
        write(os.path.join(out, "worker.out"), text)

    def defer(self, unit):
        # What foreman appends to run.log when its detached run finds the
        # pool full (refuse_capacity; launch_detached opens it to append).
        append(os.path.join(self.runs, "t1", unit, "run.log"), DEFERRAL)

    def deferral_wake(self):
        return self.step(resume=True, wake=foreman_wake(
            "knuth-t1-s01", "deferred: " + FULL))

    def test_a_chain_queues_one_unit_and_returns(self):
        self.assertEqual(self.step(), "queued")
        self.assertEqual([c[0] for c in self.launched], ["s01"])
        unit, tree, out, tree_there, record_there = self.launched[0]
        self.assertTrue(tree_there)
        # The record names the patch, so it waits until the unit ends.
        self.assertFalse(record_there)
        self.assertTrue(os.path.isdir(tree))

    def test_the_units_end_finishes_it_and_queues_the_next(self):
        self.step()
        tree = self.launched[0][1]
        self.finish("s01")
        self.assertEqual(self.step(resume=True), "queued")
        self.assertEqual([c[0] for c in self.launched], ["s01", "k01"])
        self.assertFalse(os.path.exists(tree))
        self.assertIn("cand/s01.patch", read(os.path.join(
            self.runs, "t1", "s01", "snapshot.txt")))
        self.assertTrue(os.path.exists(os.path.join(
            self.runs, "t1", "s01", "outside-lane.txt")))

    def test_a_deferred_unit_keeps_its_tree_for_the_later_run(self):
        self.how = "deferred"
        self.assertEqual(self.step(), "queued")
        self.assertTrue(os.path.isdir(self.launched[0][1]))

    def test_a_second_chain_of_the_tag_is_refused(self):
        self.step()
        self.assertEqual(self.step(), "busy")
        self.assertEqual(len(self.launched), 1)

    def assert_the_deferral_ending_pauses(self, wake):
        # A deferred record that was cancelled, or ended without starting
        # (deferred_launch.py's notices), wakes the launcher (the driver)
        # with no worker output in --out. A deferral is a wait, not a
        # failure (Main msg 690: Argon's s16, cancelled to pause the chain
        # on 2026-11-10, was recorded as a LAUNCH FAILURE): the chain
        # pauses, the unit's tree is removed, the run is kept aside
        # unscored, and a start resumes at the same unit.
        self.step()
        tree = self.launched[0][1]
        self.assertEqual(self.step(resume=True, wake=wake), "paused")
        self.assertFalse(os.path.exists(tree))
        self.assertTrue(os.path.isdir(os.path.join(
            self.runs, "t1", "s01.deferral-ended-1")))
        self.assertFalse(os.path.exists(os.path.join(
            self.runs, "t1", "s01.launch-fail-1")))
        self.assertEqual(self.step(), "queued")
        self.assertEqual([u for u, *_ in self.launched], ["s01", "s01"])

    def test_a_cancelled_deferral_pauses_the_chain(self):
        self.assert_the_deferral_ending_pauses(
            "deferred launch dl-1 cancelled")

    def test_a_deferral_whose_entry_left_the_chains_pauses_the_chain(self):
        self.assert_the_deferral_ending_pauses(
            "deferred launch dl-1 ended: agy/m is on no model chain")

    def test_a_deferral_wake_leaves_the_unit_waiting(self):
        # The detached run found the pool full: foreman left a deferred
        # record and woke the launcher once with "deferred: WHY"
        # (foreman.py, main's end). The record runs the unit later, in its
        # tree, and wakes the driver again when it ends.
        self.step()
        tree = self.launched[0][1]
        out = os.path.join(self.runs, "t1", "s01")
        self.defer("s01")
        self.assertEqual(self.deferral_wake(), "waiting")
        self.assertTrue(os.path.isdir(tree))
        self.assertFalse(os.path.exists(os.path.join(out, "snapshot.txt")))
        self.assertEqual(self.step(), "busy")
        self.finish("s01")
        self.assertEqual(self.step(resume=True), "queued")
        self.assertEqual([c[0] for c in self.launched], ["s01", "k01"])
        self.assertFalse(os.path.exists(tree))

    def test_a_deferral_that_cannot_start_is_a_launch_failure(self):
        # deferred_launch tells the launcher when a record cannot start (its
        # script gone): a launch that failed, unlike a cancelled record. The
        # unit's run.log holds only the first deferral.
        self.step()
        self.defer("s01")
        self.deferral_wake()
        self.assertEqual(self.step(
            resume=True, wake="deferred launch dl-1-ab ended: it cannot "
            "start (No such file or directory)"), "launch")
        self.assertTrue(os.path.isdir(os.path.join(
            self.runs, "t1", "s01.launch-fail-1")))

    def test_a_worker_error_is_no_answer_and_stops_the_chain(self):
        # A route the provider does not serve fails every unit at once
        # (c3-cf-nemotron-3-120b, 13 units); a failed run gives no answer,
        # never a miss (docs/rules/process/fail-no-answer.md).
        self.step()
        out = os.path.join(self.runs, "t1", "s01")
        write(os.path.join(out, "run.log"), "ok\n")
        write(os.path.join(out, "worker.out"), "")
        write(os.path.join(out, "worker.jsonl"),
              '{"type":"error","error":{"type":"provider.no-route",'
              '"message":"Model unavailable: cloudflare-workers-ai/@cf/x"}}'
              "\n")
        self.assertEqual(self.step(resume=True), "no-answer")
        self.assertEqual(len(self.launched), 1)
        self.assertEqual(self.asked, 0)
        self.assertTrue(os.path.isdir(os.path.join(
            self.runs, "t1", "s01.no-answer-1")))

    def test_a_worker_error_after_text_is_no_answer(self):
        self.step()
        out = os.path.join(self.runs, "t1", "s01")
        write(os.path.join(out, "run.log"), "ok\n")
        write(os.path.join(out, "worker.out"), "Reading the diff.\n")
        write(os.path.join(out, "worker.jsonl"),
              '{"type":"text","part":{"text":"Reading the diff."}}\n'
              '{"type":"error","error":{"type":"provider.overloaded"}}\n')
        self.assertEqual(self.step(resume=True), "no-answer")

    def test_a_run_with_no_output_is_no_answer(self):
        self.step()
        out = os.path.join(self.runs, "t1", "s01")
        write(os.path.join(out, "run.log"), "ok\n")
        write(os.path.join(out, "worker.out"), "")
        self.assertEqual(self.step(resume=True), "no-answer")

    def test_an_answer_quoting_an_error_event_is_an_answer(self):
        self.step()
        self.finish("s01")
        write(os.path.join(self.runs, "t1", "s01", "worker.jsonl"),
              '{"type":"text","part":{"text":"not {\\"type\\":\\"error\\"}"}}'
              "\n")
        self.assertEqual(self.step(resume=True), "queued")

    def test_a_rerun_that_finds_its_record_cancelled_pauses_the_chain(self):
        # A sweep's re-run whose record was cancelled meanwhile prints this
        # after the last "deferred as" line and stops (foreman.py,
        # refuse_capacity): the same cancel as the notice above, so the
        # chain pauses, unscored, and a start resumes at the unit.
        self.step()
        self.defer("s01")
        self.deferral_wake()
        append(os.path.join(self.runs, "t1", "s01", "run.log"),
               "foreman: the deferred launch dl-1794285622-e121f4 was "
               "cancelled; not starting.\n")
        self.assertEqual(self.step(
            resume=True, wake=foreman_wake(
                "knuth-t1-s01", "refused: the deferred launch "
                "dl-1794285622-e121f4 was cancelled")), "paused")
        self.assertTrue(os.path.isdir(os.path.join(
            self.runs, "t1", "s01.deferral-ended-1")))
        self.assertEqual(self.step(), "queued")

    def test_a_deferred_run_that_errors_is_no_answer(self):
        self.step()
        self.defer("s01")
        self.deferral_wake()
        out = os.path.join(self.runs, "t1", "s01")
        append(os.path.join(out, "run.log"), "ok\n")
        write(os.path.join(out, "worker.out"), "")
        write(os.path.join(out, "worker.jsonl"),
              '{"type":"error","error":{"type":"provider.no-route"}}\n')
        self.assertEqual(self.step(resume=True), "no-answer")

    def test_a_deferred_run_with_no_verdict_is_left_to_the_scorer(self):
        self.step()
        self.defer("s01")
        self.deferral_wake()
        self.finish("s01", text="The diff looks fine to me.\n")
        self.assertEqual(self.step(resume=True), "queued")
        self.assertTrue(os.path.isdir(os.path.join(self.runs, "t1", "s01")))

    def test_a_unit_the_sweep_deferred_again_is_judged_by_its_last_run(self):
        # A sweep's re-run that is deferred again appends its lines and
        # wakes nobody (foreman.py, main's end); the run that starts later
        # wakes the driver.
        self.step()
        self.defer("s01")
        self.deferral_wake()
        self.defer("s01")
        self.finish("s01")
        self.assertEqual(self.step(resume=True), "queued")

    def test_a_refusal_after_a_deferral_is_a_refusal(self):
        self.step()
        self.defer("s01")
        self.deferral_wake()
        append(os.path.join(self.runs, "t1", "s01", "run.log"),
               "foreman: the lane is gone; not starting.\n")
        self.assertEqual(self.step(resume=True), "quota")

    def test_a_quota_refusal_after_a_deferral_waits_again(self):
        self.step()
        self.defer("s01")
        self.deferral_wake()
        append(os.path.join(self.runs, "t1", "s01", "run.log"),
               "foreman: provider.quota: usage limit reached; not starting.\n")
        self.assertEqual(self.step(resume=True), "waiting")
        self.assertEqual([u for u, _, _ in self.deferred], ["s01"])

    def test_a_wake_for_another_step_is_ignored(self):
        # Only the unit in flight's run may end it.
        self.step()
        self.assertEqual(self.step(resume=True, wake=foreman_wake(
            "knuth-t1-k01", "FIX")), "waiting")
        self.assertTrue(os.path.isdir(self.launched[0][1]))
        self.finish("s01")
        self.assertEqual(self.step(resume=True), "queued")

    def daily_limit(self, unit, error):
        out = os.path.join(self.runs, "t1", unit)
        append(os.path.join(out, "run.log"), "ok\n")
        write(os.path.join(out, "worker.out"), "")
        write(os.path.join(out, "worker.jsonl"), json.dumps(
            {"type": "error", "error": {"type": "provider.rate-limit",
                                        "message": error}}) + "\n")

    def test_a_unit_ending_on_a_daily_limit_waits_for_the_reset(self):
        # Cloudflare's answer once the day's 10,000 free neurons are spent
        # (c3-cf-glm-4.7-flash s05, 2026-11-10): the unit runs again after
        # the reset, as a deferred launch the sweep starts once the entry's
        # mark has cleared (Main msg 603).
        self.step()
        tree = self.launched[0][1]
        self.daily_limit("s01", "AiError: AiError: you have used up your "
                         "daily free allocation of 10,000 neurons, please "
                         "upgrade to Cloudflare's Workers Paid plan")
        self.assertEqual(self.step(resume=True), "waiting")
        self.assertEqual([(u, d[:11], p) for u, d, p in self.deferred],
                         [("s01", "daily limit", True)])
        self.assertEqual(self.holds[0][1], "next-utc-midnight")
        self.assertTrue(os.path.isdir(tree))
        self.assertTrue(os.path.isdir(os.path.join(
            self.runs, "t1", "s01.daily-limit-1")))
        self.assertEqual(os.listdir(os.path.join(self.runs, "t1", "s01")),
                         ["prompt.md"])
        self.assertEqual(self.step(), "busy")
        self.finish("s01")
        self.assertEqual(self.step(resume=True), "queued")

    CF_REFUSAL = ("AiError: AiError: you have used up your daily free "
                  "allocation of 10,000 neurons")

    def test_a_daily_limit_the_meter_contradicts_holds_nothing(self):
        # On 2026-11-11 Workers AI refused s05 at 00:02Z and 03:09Z while
        # the meter read 0% of the day (Main msg 667): the entry is not
        # held to the next midnight; the unit is deferred, and the meter
        # read before its re-run decides.
        self.meter = self.read_meter
        reset = "2026-11-12T00:00:00Z"
        self.readings = [(0.0, reset), (0.0, reset)]
        self.step()
        self.daily_limit("s01", self.CF_REFUSAL)
        self.assertEqual(self.step(resume=True), "waiting")
        self.assertEqual(self.holds, [])
        self.assertEqual([u for u, _, _ in self.deferred], ["s01"])

    def test_a_second_stale_refusal_holds_to_the_meters_reset(self):
        # Workers AI went on refusing at 0% from 03:09Z to 09:05Z on
        # 2026-11-11. The first stale refusal holds nothing; a second of the
        # same unit holds the entry to the meter's reset, so the sweep does
        # not re-run it into the same refusal every round (style 1.12).
        self.meter = self.read_meter
        reset = "2026-11-11T21:00:00Z"
        self.readings = [(0.0, reset), (0.0, reset), (0.0, reset)]
        self.step()
        self.daily_limit("s01", self.CF_REFUSAL)
        self.assertEqual(self.step(resume=True), "waiting")
        self.assertEqual(self.holds, [])
        self.daily_limit("s01", self.CF_REFUSAL)
        self.assertEqual(self.step(resume=True), "waiting")
        self.assertEqual([until for _, until in self.holds], [reset])
        self.assertTrue(os.path.isdir(os.path.join(
            self.runs, "t1", "s01.daily-limit-2")))

    def test_a_daily_limit_the_meter_confirms_holds_to_its_reset(self):
        self.meter = self.read_meter
        reset = "2026-11-12T00:00:00Z"
        self.readings = [(80.0, reset), (100.0, reset)]
        self.step()
        self.daily_limit("s01", self.CF_REFUSAL)
        self.assertEqual(self.step(resume=True), "waiting")
        self.assertEqual([until for _, until in self.holds], [reset])

    def test_a_held_unit_is_deferred_until_its_hold_ends(self):
        # F971 (Main 519): the hold's end goes with the deferred unit.
        self.meter = self.read_meter
        reset = "2026-11-12T00:00:00Z"
        self.readings = [(80.0, reset), (100.0, reset)]
        self.step()
        self.daily_limit("s01", self.CF_REFUSAL)
        self.assertEqual(self.step(resume=True), "waiting")
        self.assertEqual(self.untils, [reset])

    def test_a_unit_the_day_cannot_cover_is_deferred_until_the_reset(self):
        self.meter = self.read_meter
        reset = "2026-11-11T00:00:00Z"
        self.readings = [(10.0, reset), (35.0, reset), (80.0, reset)]
        self.step()
        self.finish("s01")
        self.assertEqual(self.step(resume=True), "waiting")
        self.assertEqual(self.untils, [reset])

    def test_a_daily_limit_with_no_reading_holds_to_midnight(self):
        self.meter = self.read_meter
        self.readings = [(80.0, "2026-11-12T00:00:00Z")]
        self.step()
        self.daily_limit("s01", self.CF_REFUSAL)
        self.assertEqual(self.step(resume=True), "waiting")
        self.assertEqual([until for _, until in self.holds],
                         ["next-utc-midnight"])

    def test_an_answer_quoting_a_daily_limit_is_an_answer(self):
        self.step()
        quote = ("none\nThe meter text 'used up your daily free "
                 "allocation' is matched too late.\n")
        self.finish("s01", text=quote)
        # foreman's summary quotes the answer, so the phrase is where
        # daily_limit() looks.
        write(os.path.join(self.runs, "t1", "s01", "summary.md"), quote)
        self.assertEqual(self.step(resume=True), "queued")
        self.assertEqual(self.deferred, [])

    def test_opencodes_free_cap_waits_for_the_reset_too(self):
        self.step()
        out = os.path.join(self.runs, "t1", "s01")
        append(os.path.join(out, "run.log"), "ok\n")
        write(os.path.join(out, "summary.md"),
              "## error\nopencode error provider.free-limit: Free usage "
              "limit reached. Connect a provider or subscribe to OpenCode "
              "Go to keep going, or switch models.\n")
        self.assertEqual(self.step(resume=True), "waiting")
        self.assertEqual(len(self.deferred), 1)

    def test_a_unit_starts_only_when_the_day_covers_its_cost(self):
        # s01 took 25 points of the day's neurons; with 80 used, k01 would
        # die partway, so it waits for the meter's reset.
        self.meter = self.read_meter
        reset = "2026-11-11T00:00:00Z"
        self.readings = [(10.0, reset), (35.0, reset), (80.0, reset)]
        self.step()
        self.finish("s01")
        self.assertEqual(self.step(resume=True), "waiting")
        self.assertEqual([u for u, _, _ in self.deferred], ["k01"])
        self.assertEqual(self.holds[0][1], reset)
        self.assertIn("25.0", self.holds[0][0])

    def test_a_unit_the_day_covers_starts(self):
        self.meter = self.read_meter
        reset = "2026-11-11T00:00:00Z"
        self.readings = [(10.0, reset), (35.0, reset), (75.0, reset)]
        self.step()
        self.finish("s01")
        self.assertEqual(self.step(resume=True), "queued")
        self.assertEqual(self.deferred, [])

    def test_the_first_unit_starts_with_no_cost_measured(self):
        self.meter = self.read_meter
        self.readings = [(90.0, "2026-11-11T00:00:00Z")]
        self.assertEqual(self.step(), "queued")
        self.assertEqual(self.deferred, [])

    def test_a_meter_that_cannot_be_read_starts_nothing(self):
        self.meter = self.read_meter
        self.assertEqual(self.step(), "guard")
        self.assertEqual(self.launched, [])

    def test_a_failed_launch_stops_the_chain(self):
        self.how = "failed"
        self.assertEqual(self.step(), "launch")
        self.how = "started"
        self.assertEqual(self.step(), "queued")  # the chain is free again

    def test_a_refusal_that_is_no_quota_stops_the_chain(self):
        self.step()
        out = os.path.join(self.runs, "t1", "s01")
        write(os.path.join(out, "run.log"),
              "foreman: the lane is gone; not starting.\n")
        self.assertEqual(self.step(resume=True), "quota")
        self.assertEqual(len(self.launched), 1)

    # What foreman left of c3-mm-m3 s13's refusal on 2026-11-11: the error
    # in summary.md, and run.log saying from-error marked nothing.
    MINIMAX_REFUSAL = (
        "opencode error provider.quota: Token Plan usage limit reached: "
        "Upgrade your Token Plan or purchase Credits for more usage. (2056)")

    def quota_refusal(self, unit="s01", error=MINIMAX_REFUSAL):
        out = os.path.join(self.runs, "t1", unit)
        write(os.path.join(out, "run.log"),
              "foreman: availability: not an availability error\n")
        write(os.path.join(out, "summary.md"),
              f"# knuth-t1-{unit}\n\n## error\n{error}\n")

    def test_the_other_plans_quotas_defer_once(self):
        # Go, ChatGPT Plus and agy refuse on their quotas too (model_chain's
        # "go-reset" and "codex-reset" rows, foreman's AGY_QUOTA_PREFIX).
        # The driver reads no meter of theirs, so it holds nothing; foreman's
        # from-error marks them to their meter's reset, and admission keeps
        # the deferred unit until then.
        for error in (
                "opencode error provider.quota: Go usage limit exceeded",
                "opencode error provider.quota: The usage limit has been "
                "reached",
                "agy quota spent: error: Individual quota reached. Resets in "
                "4h45m45s."):
            with self.subTest(error=error):
                self.setUp()
                self.step()
                self.quota_refusal(error=error)
                self.assertEqual(self.step(resume=True), "waiting")
                self.assertEqual(self.holds, [])
                self.assertEqual([u for u, _, _ in self.deferred], ["s01"])

    def test_a_quota_refusal_waits_for_the_meters_release(self):
        # MiniMax refused c3-mm-m3 s13 at 20:34Z on 2026-11-11 and the
        # chain stopped; its five-hour window reset hours later with
        # nothing to restart it (Main msg 682).
        reset = "2026-11-12T04:48:02Z"
        self.release = lambda: (100.0, reset)
        self.step()
        tree = self.launched[0][1]
        self.quota_refusal()
        self.assertEqual(self.step(resume=True), "waiting")
        self.assertEqual([u for u, _, _ in self.deferred], ["s01"])
        self.assertEqual([until for _, until in self.holds], [reset])
        self.assertTrue(os.path.isdir(tree))
        self.assertTrue(os.path.isdir(os.path.join(
            self.runs, "t1", "s01.quota-limit-1")))
        self.finish("s01")
        self.assertEqual(self.step(resume=True), "queued")

    def test_a_quota_refusal_the_meter_contradicts_holds_nothing(self):
        self.release = lambda: (31.0, "2026-11-12T04:48:02Z")
        self.step()
        self.quota_refusal()
        self.assertEqual(self.step(resume=True), "waiting")
        self.assertEqual(self.holds, [])
        self.assertEqual([u for u, _, _ in self.deferred], ["s01"])

    def test_a_quota_refusal_with_no_meter_holds_nothing(self):
        # No meter gives no release, and no guess stands in for one: the
        # sweep's next re-run asks the provider again.
        self.step()
        self.quota_refusal()
        self.assertEqual(self.step(resume=True), "waiting")
        self.assertEqual(self.holds, [])
        self.assertEqual([u for u, _, _ in self.deferred], ["s01"])

    def test_a_second_quota_refusal_with_no_meter_stops_the_chain(self):
        # Nothing says when the quota ends, so the unit is not re-run blind
        # every sweep (style 1.12): the second refusal stops the chain, as
        # any refusal did before F860.
        self.step()
        self.quota_refusal()
        self.assertEqual(self.step(resume=True), "waiting")
        self.quota_refusal()
        self.assertEqual(self.step(resume=True), "quota")
        self.assertEqual(self.holds, [])

    def test_a_second_quota_refusal_the_meter_contradicts_holds(self):
        reset = "2026-11-12T04:48:02Z"
        self.release = lambda: (31.0, reset)
        self.step()
        self.quota_refusal()
        self.assertEqual(self.step(resume=True), "waiting")
        self.assertEqual(self.holds, [])
        self.quota_refusal()
        self.assertEqual(self.step(resume=True), "waiting")
        self.assertEqual([until for _, until in self.holds], [reset])

    def test_stop_now_ends_the_chain_after_a_unit(self):
        self.step()
        self.finish("s01")
        self.stops = ["stop: recall at best 37 of 41"]
        self.assertEqual(self.step(resume=True), "stop")
        self.assertEqual(len(self.launched), 1)

    def test_a_stop_is_logged_as_history_naming_its_unit(self):
        # A stop is no stored verdict (F872): the log keeps "stopped after
        # unit X by scorer Y", and nothing stored refuses a later start.
        self.step()
        self.finish("s01")
        self.stops = ["o/m [1B] (scorer 0123456789ab): stop"]
        self.step(resume=True)
        stops = [line for line in self.logged if "stop-now" in line]
        self.assertEqual(len(stops), 1)
        self.assertIn("after s01", stops[0])

    def test_a_start_after_a_stop_runs_and_asks_the_scorer_again(self):
        # Nothing stored refuses the start; the scorer of that day is asked
        # after its unit, and says go once the rule no longer stops.
        self.step()
        self.finish("s01")
        self.stops = ["stop: recall at best 37 of 41"]
        self.assertEqual(self.step(resume=True), "stop")
        self.assertEqual(self.step(), "queued")
        self.assertEqual([c[0] for c in self.launched], ["s01", "k01"])
        asked = self.asked
        self.finish("k01")
        self.assertEqual(self.step(
            resume=True,
            wake="knuth-t1-k01 finished: FIX; summary /x/summary.md"), "done")
        self.assertEqual(self.asked, asked + 1)

    def test_stop_now_is_not_asked_before_the_first_unit(self):
        self.step()
        self.assertEqual(self.asked, 0)

    def test_the_last_units_end_ends_the_chain(self):
        self.step(units=("s01",))
        self.finish("s01")
        self.assertEqual(self.step(resume=True, units=("s01",)), "done")
        self.assertEqual(self.step(units=("s01",)), "done")

    def test_a_resume_with_nothing_in_flight_starts_nothing(self):
        self.assertEqual(self.step(resume=True), "idle")
        self.assertEqual(self.launched, [])


class RouteGuardTest(unittest.TestCase):

    MODELS = "opencode/deepseek-v4.1-flash-free\ncloudflare-workers-ai/@cf/z\n"

    def test_a_listed_model_passes(self):
        guard = screen_driver.route_guard(
            lambda: (0, self.MODELS), "cloudflare-workers-ai/@cf/z")
        self.assertIsNone(guard("s01"))

    def test_an_unlisted_model_is_refused(self):
        # opencode answered provider.no-route for every unit of a model
        # missing from `opencode models`.
        guard = screen_driver.route_guard(
            lambda: (0, self.MODELS), "cloudflare-workers-ai/@cf/nemotron")
        self.assertIn("not in `opencode models`", guard("s01"))

    def test_a_list_that_cannot_be_read_refuses(self):
        for answer in ((1, self.MODELS), (0, ""), (None, "")):
            guard = screen_driver.route_guard(
                lambda a=answer: a, "cloudflare-workers-ai/@cf/z")
            self.assertIn("cannot list", guard("s01"))

    def test_flags_joined_by_equals_are_read(self):
        self.assertEqual(screen_driver.opencode_model(
            ["--backend=opencode", "--model=cloudflare-workers-ai/@cf/z"]),
            "cloudflare-workers-ai/@cf/z")

    def test_pin_reason_is_not_a_model_flag(self):
        for reason in ("keep this model", "--model=decoy",
                       "--backend=claude"):
            for pin in (["--pin-model", reason],
                        ["--pin-model=" + reason]):
                with self.subTest(pin=pin):
                    self.assertEqual(screen_driver.opencode_model(
                        [*pin, "--backend=opencode", "--model=real/model"]),
                        "real/model")
                    self.assertIsNone(screen_driver.opencode_model(
                        [*pin, "--backend=opencode"]))

    def test_model_and_backend_after_double_dash_are_not_flags(self):
        self.assertIsNone(screen_driver.opencode_model(
            ["--pin-model", "reason", "--", "--backend=opencode",
             "--model=positional/model"]))
        self.assertEqual(screen_driver.opencode_model(
            ["--backend=opencode", "--model=real/model", "--",
             "--model=positional/model"]), "real/model")

    def test_a_configured_local_model_with_an_effort_passes(self):
        # opencode_model's docstring says why. c3-qwen3.8-27b s03 was
        # refused on 2026-11-10 (Main msg 643).
        model = screen_driver.opencode_model(
            ["--backend", "opencode", "--model", "yubaba/qwen3.8-27b#medium"])
        guard = screen_driver.route_guard(
            lambda: (0, "totoro/qwen3.5-9b\nyubaba/qwen3.8-27b\n"), model)
        self.assertIsNone(guard("s03"))

    def test_an_entry_on_another_backend_is_not_asked(self):
        self.assertIsNone(screen_driver.opencode_model(
            ["--backend", "claude", "--model", "x"]))
        model = "cloudflare-workers-ai/@cf/z"
        self.assertEqual(screen_driver.opencode_model(
            ["--backend", "opencode", "--model", model]), model)


class ChainGuardsTest(unittest.TestCase):
    """A chain leaves a reset-bound wait to foreman's admission."""

    ENTRY = "cloudflare-workers-ai/@cf/z"
    NVIDIA = "nvidia/z-ai/glm-5.3-flash"

    def guards(self, chain):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        agents = os.path.join(d.name, "tools", "agents")
        write(os.path.join(agents, "model_chain.py"),
              "print('  1. cloudflare-workers-ai/@cf/z [free] exhausted "
              "cloudflare-workers-ai until 2026-11-11T00:00:00Z (x)')\n")
        write(os.path.join(agents, "cloudflare_meter.py"),
              "print('daily  100.0% used  resets 2026-11-11T00:00:00Z')\n")
        args = screen_driver.parse_args(
            ArgsTest.BASE[:0] + [self.ENTRY] + ArgsTest.BASE[1:]
            + (["--chain", "--keys", "k"] if chain else []),
            {"HOME": d.name}, cwd=d.name)
        return [g("s01") for g in screen_driver.production_guards(
            self.ENTRY, d.name, d.name, args)]

    def test_a_run_stops_on_the_mark_and_the_meter(self):
        self.assertEqual(len([w for w in self.guards(False) if w]), 2)

    def test_an_nvidia_entry_waits_on_no_other_job(self):
        # NVIDIA's free API limits requests (40 a minute, 10,000 a day:
        # build.nvidia.com/faq), not concurrent jobs, and other foremen
        # run NVIDIA jobs side by side; a busy guard only starved the
        # screens (Main msg 871).
        args = screen_driver.parse_args(
            [self.NVIDIA] + ArgsTest.BASE[1:] + ["--chain", "--keys", "k"],
            {"HOME": os.getcwd()}, cwd=".")
        self.assertEqual(screen_driver.production_guards(
            self.NVIDIA, ".", ".", args), [])

    def test_a_minimax_entry_reads_no_meter(self):
        # F1234: the MiniMax plan is cancelled and its meter gone; a run
        # stops on the chain's mark alone.
        entry = "minimax-coding-plan/MiniMax-M3"
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        args = screen_driver.parse_args(
            [entry] + ArgsTest.BASE[1:], {"HOME": d.name}, cwd=d.name)
        self.assertEqual(len(screen_driver.production_guards(
            entry, d.name, d.name, args)), 1)

    def test_a_chain_leaves_both_to_admission(self):
        # foreman's admission defers a marked entry and a Workers AI day at
        # its ceiling; the sweep starts the unit once admission admits it
        # (Main msg 603), so the chain waits rather than ends.
        self.assertEqual([w for w in self.guards(True) if w], [])


class HoldEntryTest(unittest.TestCase):

    def test_the_entry_is_marked_exhausted_until_the_reset(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        write(os.path.join(d.name, "tools", "agents", "model_chain.py"),
              FAKE_FOREMAN.replace("launched", "marked"))
        lines = []
        screen_driver.hold_entry(d.name, "cloudflare-workers-ai/@cf/z",
                                 lines.append)("80.0% used",
                                               "2026-11-11T00:00:00Z")
        args = read(os.path.join(d.name, "tools", "agents", "args"))
        self.assertEqual(args.split("\n"), [
            "exhausted", "cloudflare-workers-ai/@cf/z", "--until",
            "2026-11-11T00:00:00Z", "--reason", "80.0% used"])
        self.assertIn("exit 0", lines[0])


class CloudflareMeterTest(unittest.TestCase):

    def test_the_reading_and_reset_are_parsed(self):
        read = screen_driver.cloudflare_reading(
            lambda: "daily  56.4% used  resets 2026-11-11T00:00:00Z\n")
        self.assertEqual(read(), (56.4, "2026-11-11T00:00:00Z"))

    def test_no_reading_is_none(self):
        for text in ("", "daily  ?% used\n", "daily  5% used\n"):
            self.assertIsNone(screen_driver.cloudflare_reading(
                lambda t=text: t)())


class ChainMeterTest(unittest.TestCase):

    def meter(self, entry):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        # Each fake answers only the arguments its meter is run with: the
        # real openrouter_meter.py without --free prints the balance, which
        # no chain meter reads.
        for name, args, line in (
                ("cloudflare_meter.py", [], "daily  56.4% used  resets R1"),
                ("openrouter_meter.py", ["--free"],
                 "free  25.0% used  resets 2026-11-11T00:00:00Z")):
            write(os.path.join(d.name, "tools", "agents", name),
                  f"import sys\nif sys.argv[1:] == {args!r}:\n"
                  f"    print({line!r})\n")
        return screen_driver.chain_meter(entry, d.name)

    def test_an_openrouter_free_entry_reads_the_accounts_free_requests(self):
        # Several :free chains share the account's 1,000 a day; each
        # starts a unit only when the day's rest covers one (Main msg 613).
        self.assertEqual(
            self.meter("openrouter/nvidia/n:free")(),
            (25.0, "2026-11-11T00:00:00Z"))

    def test_a_workers_ai_entry_reads_the_neurons(self):
        self.assertEqual(self.meter("cloudflare-workers-ai/@cf/m")(),
                         (56.4, "R1"))

    def test_other_entries_have_no_meter(self):
        for entry in ("openrouter/qwen/paid", "yubaba/q", "nvidia/m"):
            self.assertIsNone(self.meter(entry))


class MinimaxReleaseTest(unittest.TestCase):

    def release(self, text):
        return screen_driver.minimax_release(lambda: text)()

    def test_a_used_up_window_gives_its_reset(self):
        self.assertEqual(self.release(
            "five-hour  100.0% used  resets 2026-11-12T04:48:02Z\n"
            "week  14.0% used  resets 2026-11-18T18:27:52Z\n"),
            (100.0, "2026-11-12T04:48:02Z"))

    def test_the_later_of_two_used_up_windows_holds(self):
        self.assertEqual(self.release(
            "five-hour  100.0% used  resets 2026-11-12T04:48:02Z\n"
            "week  100.0% used  resets 2026-11-18T18:27:52Z\n"),
            (100.0, "2026-11-18T18:27:52Z"))

    def test_room_gives_the_fullest_window(self):
        self.assertEqual(self.release(
            "five-hour  31.0% used  resets 2026-11-12T04:48:02Z\n"
            "week  14.0% used  resets 2026-11-18T18:27:52Z\n"),
            (31.0, "2026-11-12T04:48:02Z"))

    def test_no_reading_is_none(self):
        self.assertIsNone(self.release(""))


class ChainReleaseTest(unittest.TestCase):

    def test_a_minimax_entry_reads_the_token_plan(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        write(os.path.join(d.name, "tools", "agents", "minimax_meter.py"),
              "print('five-hour  100.0% used  resets R5')\n")
        self.assertEqual(
            screen_driver.chain_release("minimax-coding-plan/m", d.name)(),
            (100.0, "R5"))

    def test_other_entries_have_no_release(self):
        for entry in ("cloudflare-workers-ai/@cf/m", "openrouter/n:free"):
            self.assertIsNone(screen_driver.chain_release(entry, "/nowhere"))


class CleanLinksTest(unittest.TestCase):

    def test_the_unscored_kinds_are_linked_where_slice_score_reads_them(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        keys = os.path.join(d.name, "KEYS.tsv")
        write(keys, "unit\tslice\tkind\tfile_re\ttext_re\tnote\n"
              "s01\tcorrectness\tpos\ta\tb\t\n"
              "k01\tcorrectness\tclean\t\t\t\n"
              "k03\tcorrectness\treal\ta\tb\t\n"
              "k09\tcorrectness\tclean\t\t\t\n")
        runs = os.path.join(d.name, "runs")
        for unit in ("s01", "k01", "k03"):
            os.makedirs(os.path.join(runs, "t1", unit))
        screen_driver.link_cleans(keys, runs, "t1")
        screen_driver.link_cleans(keys, runs, "t1")  # twice is the same
        clean = os.path.join(runs, "t1-clean-correctness")
        self.assertEqual(sorted(os.listdir(clean)), ["k01", "k03"])
        self.assertEqual(os.path.realpath(os.path.join(clean, "k01")),
                         os.path.realpath(os.path.join(runs, "t1", "k01")))


STOP_SCORE = """import sys
print("model\\tslice\\tanswer\\twhy")
print("t1\\tcorrectness\\tstop\\trecall: at best 37 of 41")
sys.exit(3)
"""
GO_SCORE = 'print("model\\tslice\\tanswer\\twhy")\n'
BAD_SCORE = 'import sys\nsys.exit("slice_score: no rows")\n'
# The grammar file the scorer's name covers beside slice_score.py.
FINDINGS_TEXT = "# grammar\n"


class StopNowCheckTest(unittest.TestCase):

    def check(self, script, findings=FINDINGS_TEXT):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        write(os.path.join(d.name, "tools", "agents", "slice_score.py"),
              script)
        if findings is not None:
            write(os.path.join(d.name, "tools", "agents",
                               "review_findings.py"), findings)
        keys = os.path.join(d.name, "KEYS.tsv")
        write(keys, "unit\tslice\tkind\tfile_re\ttext_re\tnote\n")
        os.makedirs(os.path.join(d.name, "runs", "t1"))
        return screen_driver.stop_now_check(d.name, keys,
                                            os.path.join(d.name, "runs"),
                                            "t1", identity="o/m [1B]")()

    def test_exit_3_is_stop_with_the_why(self):
        self.assertIn("recall: at best 37 of 41", self.check(STOP_SCORE))

    def test_exit_0_is_go(self):
        self.assertIsNone(self.check(GO_SCORE))

    def test_the_stop_names_the_scorer_that_said_it(self):
        # F872: a stop is history, "stopped by scorer Y", where Y covers the
        # grammar that read the answers as well as the rule.
        texts = {"tools/agents/slice_score.py": STOP_SCORE.encode(),
                 "tools/agents/review_findings.py": FINDINGS_TEXT.encode()}
        digest = slice_score.scorer_digest(texts.__getitem__)[:12]
        self.assertIn(f"(scorer {digest})", self.check(STOP_SCORE))

    def test_an_unreadable_scorer_is_no_answer_not_a_crash(self):
        # Hashed before the run: a scorer missing then gives the no-answer
        # stop, with its end notice, instead of an OSError out of chain_step.
        why = self.check(STOP_SCORE, findings=None)
        self.assertIn("slice_score gave no answer", why)
        self.assertIn("review_findings.py", why)

    def test_the_stop_names_the_stop_row_not_a_line_on_stderr(self):
        # slice_score writes the findings of alarms to stderr; the history
        # line names the stop rule, its stdout row.
        why = self.check(STOP_SCORE.replace(
            "sys.exit(3)", 'print("t1\\tcorrectness\\tk01\\tb.py:1\\t'
            'not a defect", file=sys.stderr)\nsys.exit(3)'))
        self.assertIn("recall: at best 37 of 41", why)
        self.assertNotIn("not a defect", why)

    def test_the_stop_names_the_rows_that_stop_not_the_last_row(self):
        # slice_score prints a row per slice in KEYS order and exits 3 when
        # any says stop: a later slice's go row is no reason to stop.
        why = self.check("""import sys
print("model\\tslice\\tanswer\\twhy")
print("t1\\ttests\\tstop\\trecall: at best 37 of 41")
print("t1\\terrors\\tstop\\trecall: at best 5 of 9")
print("t1\\tevidence\\tgo\\trecall at best 9 of 9 proves 0.7")
sys.exit(3)
""")
        self.assertIn("tests: recall: at best 37 of 41", why)
        self.assertIn("errors: recall: at best 5 of 9", why)
        self.assertNotIn("evidence", why)

    def test_no_answer_stops_too(self):
        # A check that fails gives no answer; spending on goes unscored.
        self.assertIn("no rows", self.check(BAD_SCORE))


class StopNowIdentityTest(unittest.TestCase):

    def test_the_stop_names_the_models_identity(self):
        # A result never names a model family alone (Main msg 693).
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        write(os.path.join(d.name, "tools", "agents", "slice_score.py"),
              STOP_SCORE)
        write(os.path.join(d.name, "tools", "agents", "review_findings.py"),
              FINDINGS_TEXT)
        keys = os.path.join(d.name, "KEYS.tsv")
        write(keys, "unit\tslice\tkind\tfile_re\ttext_re\tnote\n")
        os.makedirs(os.path.join(d.name, "runs", "t1"))
        why = screen_driver.stop_now_check(
            d.name, keys, os.path.join(d.name, "runs"), "t1",
            identity="y/q#medium [27B dense; Q4; route y; effort medium]")()
        self.assertIn("y/q#medium [27B dense; Q4; route y; effort medium]",
                      why)
        self.assertIn("recall: at best 37 of 41", why)


# The identity's columns (Main msgs 693, 694): the model, the serving
# variables that change its output, each with its source, and the route
# only as a label.
IDENTITY_COLUMNS = ("entry", "total", "active", "size_source", "precision",
                    "precision_source", "context", "context_source",
                    "effort", "effort_source", "route")
IDENTITY_HEADER = "\t".join(IDENTITY_COLUMNS) + "\n"


def identity_row(entry="o/m", **values):
    """A table row for `entry`: complete unless `values` says otherwise."""
    row = {"total": "428B", "active": "23B", "size_source": "model card",
           "precision": "BF16", "precision_source": "endpoint page",
           "context": "131072", "context_source": "model page",
           "effort": "high", "effort_source": "the entry's variant",
           "route": "o"}
    row.update(entry=entry, **values)
    return "\t".join(row[c] for c in IDENTITY_COLUMNS) + "\n"


class ModelIdentityTest(unittest.TestCase):

    def table(self, rows):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        path = os.path.join(d.name, "model_identity.tsv")
        write(path, IDENTITY_HEADER + rows)
        return path

    def test_a_dense_model_on_record(self):
        path = self.table(identity_row(
            "y/q#medium", total="27.32B", active="dense",
            precision="Q4_K_M GGUF", context="131072", effort="medium",
            route="yubaba llama.cpp"))
        identity, why = screen_driver.model_identity(path, "y/q#medium")
        self.assertIsNone(why)
        self.assertEqual("y/q#medium [27.32B dense; precision Q4_K_M GGUF; "
                         "context 131072; effort medium; route yubaba "
                         "llama.cpp]", identity)

    def test_a_mixture_of_experts_names_its_active_parameters(self):
        identity, why = screen_driver.model_identity(
            self.table(identity_row()), "o/m")
        self.assertIsNone(why)
        self.assertIn("428B total, 23B active", identity)

    def test_an_unknown_value_is_on_record_as_unknown(self):
        # Unknown is written as unknown, never guessed (Main msg 694).
        identity, why = screen_driver.model_identity(
            self.table(identity_row(precision="unknown",
                                    context="unknown")), "o/m")
        self.assertIsNone(why)
        self.assertIn("precision unknown; context unknown", identity)

    def test_undisclosed_is_written_as_unknown(self):
        for field, value in (("precision", "undisclosed"),
                             ("precision_source", "Undisclosed by MiniMax"),
                             ("context", "UNDISCLOSED")):
            with self.subTest(field=field):
                identity, why = screen_driver.model_identity(
                    self.table(identity_row(**{field: value})), "o/m")
                self.assertIsNone(identity)
                self.assertIn(f"{field} says undisclosed: write unknown",
                              why)

    def test_a_model_off_the_record_has_no_identity(self):
        path = self.table(identity_row())
        identity, why = screen_driver.model_identity(path, "o/other")
        self.assertIsNone(identity)
        self.assertIn("o/other is not in", why)
        self.assertIn(path, why)

    def test_a_blank_field_is_no_identity(self):
        # Every value cites its source (Main msg 694).
        for field in IDENTITY_COLUMNS[1:]:
            with self.subTest(field=field):
                identity, why = screen_driver.model_identity(
                    self.table(identity_row(**{field: " "})), "o/m")
                self.assertIsNone(identity)
                self.assertIn(f"no {field}", why)

    def test_a_duplicate_row_is_no_identity(self):
        # Two rows of one entry would be two identities for one result;
        # a model served two ways is two entries (Main msg 694).
        path = self.table(identity_row() + identity_row(precision="FP8"))
        identity, why = screen_driver.model_identity(path, "o/m")
        self.assertIsNone(identity)
        self.assertIn("o/m has 2 rows in", why)

    def test_a_missing_table_is_no_identity(self):
        identity, why = screen_driver.model_identity("/nonexistent/t.tsv",
                                                     "o/m")
        self.assertIsNone(identity)
        self.assertIn("/nonexistent/t.tsv", why)


# The checked-in table, a data file of this test: the checkout's root is
# two directories up in the runfiles.
CHECKED_IN_TABLE = screen_driver.identity_table(
    os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))


class CheckedInIdentityTest(unittest.TestCase):
    """The checked-in table holds every entry screened by 2026-11-12, the
    Cloudflare free-tier entries F973 screens and the Max seats F1012
    screens cheapest first (low, then medium)."""

    SCREENED = (
        "yubaba/qwen3.8-27b#medium",
        "openrouter/thinkingmachines/inkling-2-small:free",
        "cloudflare-workers-ai/@cf/zai-org/glm-4.7-flash",
        "cloudflare-workers-ai/@cf/nvidia/nemotron-3-120b-a12b",
        "cloudflare-workers-ai/@cf/google/gemma-4-26b-a4b-it",
        "cloudflare-workers-ai/@cf/openai/gpt-oss-20b",
        "cloudflare-workers-ai/@cf/openai/gpt-oss-120b",
        "cloudflare-workers-ai/@cf/meta/llama-4-scout-17b-16e-instruct",
        "cloudflare-workers-ai/@cf/mistralai/mistral-small-3.1-24b-instruct",
        "cloudflare-workers-ai/@cf/meta/llama-3.3-70b-instruct-fp8-fast",
        "cloudflare-workers-ai/@cf/qwen/qwen2.5-coder-32b-instruct",
        "openrouter/nvidia/nemotron-3.5-super-vl:free",
        "openrouter/nvidia/nemotron-3-ultra-550b-a55b:free",
        "nvidia/z-ai/glm-5.3-flash",
        "agy/gemini-4-argon-high",
        "agy/gemini-4-carbon-high",
        "agy/gemini-3.8-flash-high",
        "agy/claude-sonnet-5-5-medium",
        "agy/claude-sonnet-5-5-high",
        "opencode/deepseek-v4.1-flash-free",
        "minimax-coding-plan/MiniMax-M3",
        "minimax-coding-plan/MiniMax-M3.1-Flash",
        "openrouter/baidu/ernie-5.5-flash-preview:free",
        "opencode-go/qwen3.8-max",
        "max/claude-opus-5-5#low",
        "max/claude-opus-5-5#medium",
        "max/claude-sonnet-5-5#low",
        "max/claude-sonnet-5-5#medium",
        "max/claude-haiku-5-5#low",
        "max/claude-haiku-5-5#medium",
    )

    def test_every_screened_entry_is_on_record(self):
        for entry in self.SCREENED:
            with self.subTest(entry=entry):
                identity, why = screen_driver.model_identity(
                    CHECKED_IN_TABLE, entry)
                self.assertIsNone(why)
                self.assertTrue(identity.startswith(entry + " ["))

    def test_yubabas_qwen_is_the_27b_q4_gguf(self):
        identity, _ = screen_driver.model_identity(
            CHECKED_IN_TABLE, "yubaba/qwen3.8-27b#medium")
        self.assertIn("27.32B dense", identity)
        self.assertIn("precision Q4_K_M", identity)
        self.assertIn("context 131072", identity)
        self.assertIn("effort medium", identity)


class MainIdentityTest(unittest.TestCase):

    IDENTITY = ("o/m [1B dense; precision BF16; context 131072; effort "
                "high; route o]")

    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.d = d.name
        self.tools = os.path.join(d.name, "tools")
        write(os.path.join(self.tools, "tools", "agents", "config",
                           "model_identity.tsv"),
              IDENTITY_HEADER + identity_row(total="1B", active="dense"))
        # A foreman session that keeps the notice --wake sends it.
        self.notice = os.path.join(d.name, "notice.txt")
        write(os.path.join(self.tools, "tools", "agents",
                           "foreman_session.py"),
              "import sys\n"
              f"open({self.notice!r}, 'w', encoding='utf-8')"
              ".write(sys.argv[2])\n")
        write(os.path.join(d.name, "corpus", "units.tsv"), "")
        self.runs = os.path.join(d.name, "runs")

    def argv(self, entry):
        return [entry, "t1", "s01", "--repo", self.d, "--tools", self.tools,
                "--corpus", os.path.join(self.d, "corpus"),
                "--narrow-map", os.path.join(self.d, "map.tsv"),
                "--runs", self.runs, "--trees", os.path.join(self.d, "trees"),
                "--flags", "--backend opencode", "--chain",
                "--keys", os.path.join(self.d, "KEYS.tsv"),
                "--wake", "SESSION"]

    def main(self, argv):
        """main with chain_step a stub that stops; (code, step kwargs)."""
        calls = []

        def chain_step(**kwargs):
            calls.append(kwargs)
            return "stop"
        stop_now_check = screen_driver.stop_now_check

        def check(*args, **kwargs):
            calls.append({"identity": kwargs.get("identity")})
            return stop_now_check(*args, **kwargs)
        with (mock.patch.object(screen_driver, "chain_step", chain_step),
              mock.patch.object(screen_driver, "stop_now_check", check)):
            code = screen_driver.main(argv, {"HOME": self.d})
        return code, calls

    def test_a_chain_off_the_record_refuses_to_start(self):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            code, calls = self.main(self.argv("o/unknown"))
        self.assertEqual(2, code)
        self.assertEqual([], calls)
        self.assertIn("o/unknown is not in", err.getvalue())
        # The hint names the row's columns (Main msg 694).
        for column in IDENTITY_COLUMNS:
            self.assertIn(column, err.getvalue())
        self.assertFalse(os.path.exists(self.runs))

    def test_a_start_on_record_names_the_identity_everywhere(self):
        with contextlib.redirect_stdout(io.StringIO()):
            code, calls = self.main(self.argv("o/m"))
        self.assertEqual(0, code)
        run_log = os.path.join(self.runs, "t1", "run.log")
        self.assertIn(f"identity: {self.IDENTITY}", read(run_log))
        self.assertEqual({"identity": self.IDENTITY}, calls[0])
        self.assertEqual(
            screen_driver.end_notice("t1", self.IDENTITY, "stop", run_log),
            read(self.notice))

    def test_a_resume_off_the_record_goes_on(self):
        # The chain started while the entry was on record; a resume that
        # stopped there would strand its unit in flight.
        state = os.path.join(self.d, "t1.chain.json")
        write(state, json.dumps({"argv": self.argv("o/gone"), "cwd": self.d,
                                 "environ": {"HOME": self.d}}))
        with contextlib.redirect_stdout(io.StringIO()):
            code, calls = self.main(["--resume", state, "s01 finished: ok"])
        self.assertEqual(0, code)
        self.assertEqual(2, len(calls))
        self.assertIn("o/gone [identity off the record: o/gone is not in",
                      read(self.notice))


class EndNoticeTest(unittest.TestCase):

    def test_the_end_notice_names_the_identity(self):
        self.assertEqual(
            "screen_driver ended (t1, o/m [1B dense; BF16; route o; "
            "effort high], stop): see /r/t1/run.log",
            screen_driver.end_notice(
                "t1", "o/m [1B dense; BF16; route o; effort high]", "stop",
                "/r/t1/run.log"))


class WaitTest(unittest.TestCase):

    def test_the_wait_returns_only_once_the_process_has_ended(self):
        # The child lives until its stdin closes; nothing here reaps it
        # before the check, so a wait that returned at once would see it
        # still running (poll() None). A zombie has ended (pidfd_open(2)).
        # stdin is closed from a timer only after the wait has begun, so a
        # wait that returned at once would return before the close.
        child = subprocess.Popen(
            [sys.executable, "-c", "import sys; sys.stdin.read()"],
            stdin=subprocess.PIPE)
        self.addCleanup(child.wait)
        closed = threading.Event()

        def close():
            closed.set()
            child.stdin.close()

        timer = threading.Timer(0.5, close)
        timer.start()
        self.addCleanup(timer.join)
        screen_driver.wait_for_exit(child.pid)
        self.assertTrue(closed.is_set())
        self.assertIsNotNone(child.poll())

    def test_a_pid_that_is_gone_has_ended(self):
        child = subprocess.Popen([sys.executable, "-c", "pass"])
        child.wait()
        screen_driver.wait_for_exit(child.pid)


if __name__ == "__main__":
    unittest.main()
