# SPDX-License-Identifier: MIT
"""Tests for land, over fake repositories (lane_fixture).

The presubmit and both merge_lane steps are not run: the copy of
bazel_gate.py at the gate checkout (<lane>.gate, the worktree land puts at
origin/main and runs every tool from, F417) is a fake that records every
invocation (argv, cwd) in a calls file and fails, prints lines or moves
origin/main as the test asks. Steps 1 and 2 are land's own git over the real
repositories; step 2 reads the review verdicts that review_verdict records in
the dashboard directory, and each test records a MERGE of dcfs-reviewer and
of dcfs-style-reviewer for the tip's tree unless it says otherwise.
"""

import io
import json
import os
import shutil
import unittest
from unittest import mock

import lane_fixture
from lane_fixture import commit, git, write
import land
import review_verdict

STYLE = "dcfs-style-reviewer"
# The trailers of the two MERGEs each test records.
TRAILERS = ("Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)\n"
            "Reviewed-By: claude-opus-5-5 (dcfs-style-reviewer, MERGE)")

# The fake gate, written into the gate checkout as
# <lane.gate>/tools/agents/bazel_gate.py and, on the branch, into the lane,
# so that the tree stays clean for step 1. It is run exactly as production
# runs it: `python3 -I tools/agents/bazel_gate.py ...` from the gate
# checkout, so its sys.argv[1:] is the step's command after the gate's name.
FAKE_GATE = """import json, os, subprocess, sys

argv = sys.argv[1:]
with open(os.environ["LAND_FAKE_CALLS"], "a", encoding="utf-8") as f:
    f.write(json.dumps({"argv": argv, "cwd": os.getcwd()}) + "\\n")

if argv[1] == "test":
    step = "presubmit"
else:
    step = "check" if "--check" in argv else "merge"
for i in range(1, int(os.environ.get("LAND_FAKE_LINES", "0")) + 1):
    print("%s line %d" % (step, i))
# merge_lane's F218 refusal as production has it: a run of the branch's own
# copy of a gate source (here, from a tree that is not a gate checkout and
# whose merge_lane.py is not origin/main's) is refused.
own_copy = step != "presubmit" and not os.getcwd().endswith(".gate") and (
    subprocess.run(["git", "diff", "--quiet", "origin/main", "HEAD", "--",
                    "tools/agents/merge_lane.py"]).returncode != 0)
if own_copy or (os.environ.get("LAND_FAKE_GATE") and step == "check"):
    print("merge_lane.py is not main's: a gating check runs from main's "
          "code, never from the branch's (F218, "
          "docs/rules/process/merge-through-merge-lane.md)")
    sys.exit(1)
if os.environ.get("LAND_FAKE_MOVE") and step == "presubmit":
    identity = dict(os.environ, GIT_AUTHOR_NAME="t",
                    GIT_AUTHOR_EMAIL="t@example.com",
                    GIT_COMMITTER_NAME="t",
                    GIT_COMMITTER_EMAIL="t@example.com")

    def git(*args):
        run = subprocess.run(["git", *args], capture_output=True, text=True,
                             check=True, env=identity)
        return run.stdout.strip()

    # A commit on top of the branch's tip: origin/main moves past HEAD while
    # the presubmit runs, which the re-check before the merge must refuse.
    moved = git("commit-tree", git("rev-parse", "HEAD^{tree}"),
                "-p", "HEAD", "-m", "moved")
    git("update-ref", "refs/remotes/origin/main", moved)
if step == "merge":
    print("INFO: Analyzed target //tools/agents:merge_lane.")
    print("INFO: Found 1 target...")
    print("merged %s of lane-%s into main: aaaaaaaa..bbbbbbbb (2 commits)"
          % (argv[argv.index("--branch") + 1],
             argv[argv.index("--lane") + 1]))
sys.exit(1 if os.environ.get("LAND_FAKE_FAIL") == step else 0)
"""


class LandFixture(lane_fixture.LaneFixture):
    """A lane on step-1 whose checkout keeps the fake gate for cleanliness,
    and whose persistent gate checkout (<lane>.gate, the worktree the foreman
    makes and land runs every tool from) carries it for land's gated steps."""

    def setUp(self):
        super().setUp()
        git(self.lane, "checkout", "-q", "-b", "step-1")
        write(os.path.join(self.lane, "tools/agents/bazel_gate.py"), FAKE_GATE)
        write(os.path.join(self.lane, ".gitignore"), "/.review/\n")
        git(self.lane, "add", "-A")
        git(self.lane, "commit", "-q", "-m", "1.2: the fake gate")
        # foreman.py prepare_gate_checkout makes the checkout; the fake, the
        # copy land's commands name, goes beside it.
        self.gate = self.lane + ".gate"
        git(self.lane, "worktree", "add", "-q", "--detach", self.gate,
            "origin/main")
        write(os.path.join(self.gate, "tools/agents/bazel_gate.py"),
              FAKE_GATE)


class LandTest(LandFixture):

    def setUp(self):
        super().setUp()
        self.calls = os.path.join(self.home, "calls.jsonl")
        write(self.calls, "")
        self.review_both()

    def review(self, verdict="MERGE", rev="HEAD", role="dcfs-reviewer",
               round_number="1"):
        """Records `verdict` for the tree of `rev` in the lane, as a
        foreman does after a review round."""
        out, err = io.StringIO(), io.StringIO()
        code = review_verdict.main(
            ["record", "--repo", self.lane,
             "--commit", git(self.lane, "rev-parse", rev),
             "--model", "claude-opus-5-5", "--role", role,
             "--verdict", verdict, "--round", round_number],
            environ={"DCFS_DASHBOARD_DIR": self.dashboard},
            stdout=out, stderr=err)
        self.assertEqual(code, 0, err.getvalue())

    def review_both(self):
        self.review()
        self.review(role=STYLE)

    def forget_reviews(self):
        shutil.rmtree(os.path.join(self.dashboard, "review"))

    def message(self, rev="HEAD"):
        return git(self.lane, "log", "-1", "--format=%B", rev)

    def land(self, fail=None, move=False, lines=0, lane="3", gate=False):
        wanted = {"LAND_FAKE_CALLS": self.calls}
        if fail:
            wanted["LAND_FAKE_FAIL"] = fail
        if move:
            wanted["LAND_FAKE_MOVE"] = "1"
        if lines:
            wanted["LAND_FAKE_LINES"] = str(lines)
        if gate:
            wanted["LAND_FAKE_GATE"] = "1"
        patch = mock.patch.dict(os.environ, wanted)
        patch.start()
        self.addCleanup(patch.stop)
        out, err = io.StringIO(), io.StringIO()
        code = land.main(["--lane", lane, "--branch", "step-1"],
                         env=self.env, stdout=out, stderr=err)
        return code, out.getvalue(), err.getvalue()

    def ran(self):
        with open(self.calls, encoding="utf-8") as f:
            return [json.loads(line) for line in f]

    # The steps' commands, as the land spec spells them (the fake sees them
    # without the `python3 -I <lane>.gate/tools/agents/bazel_gate.py` in
    # front), with the directory of the tree each runs in: the lane's warm
    # Bazel base for the presubmit, the gate checkout (main's tip) for the
    # merge_lane steps.
    PRESUBMIT = ["bazel", "test", "--config=presubmit", "//...",
                 "--ui_event_filters=+info,+stdout,+stderr,+fail",
                 "--test_output=errors"]
    CHECK = ["bazel", "run", "//tools/agents:merge_lane", "--", "--check",
             "--lane", "3", "--branch", "step-1"]
    MERGE = ["bazel", "run", "//tools/agents:merge_lane", "--",
             "--lane", "3", "--branch", "step-1"]

    def test_success_runs_the_steps_in_order_in_the_lane(self):
        code, out, err = self.land()

        self.assertEqual(code, 0)
        self.assertEqual(err, "")
        self.assertEqual([call["argv"] for call in self.ran()],
                         [self.PRESUBMIT, self.CHECK, self.MERGE])
        self.assertEqual([call["cwd"] for call in self.ran()],
                         [self.lane, self.gate, self.gate])
        # Each command's line names the gate checkout's copy of the harness,
        # so nothing land runs is the branch's own (F417).
        for name in ("presubmit", "check", "merge"):
            with open(os.path.join(
                    self.lane, ".review", "land-%s.log" % name),
                      encoding="utf-8") as f:
                self.assertIn("$ python3 -I %s/tools/agents/bazel_gate.py"
                              % self.gate, f.read())
        merged_lines = [
            line for line in out.splitlines()
            if not line.startswith("land: ")
        ]
        self.assertEqual(
            merged_lines,
            ["merged step-1 of lane-3 into main: aaaaaaaa..bbbbbbbb "
             "(2 commits)"])
        for number, name in ((1, "ancestor"), (2, "review"), (3, "presubmit"),
                             (4, "check"), (5, "merge")):
            self.assertIn("land: step %d (%s) started" % (number, name), out)
            self.assertIn("land: step %d (%s) done in " % (number, name), out)
        # Step 1 is land's own git: its log holds the fetch it ran.
        with open(os.path.join(self.lane, ".review/land-ancestor.log"),
                  encoding="utf-8") as f:
            self.assertIn("$ git fetch -q origin", f.read())

    def test_a_missing_lane_is_refused_at_step_1(self):
        code, out, err = self.land(lane="9")

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed: no lane-9 at ", err)
        self.assertEqual(self.ran(), [])
        self.assertFalse(os.path.isdir(
            os.path.join(self.env.lanes_root, "lane-9")))

    def test_a_dirty_tree_is_refused_at_step_1(self):
        write(os.path.join(self.lane, "tools/repo_shape.py"), "# edited\n")

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed:", err)
        self.assertIn(
            "rebase onto origin/main in the lane and run land again", err)
        self.assertEqual(self.ran(), [])

    def test_a_branch_behind_origin_main_is_refused_at_step_1(self):
        commit(self.main, "1.4: main work", name="other")

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed:", err)
        self.assertIn("origin/main is not an ancestor of HEAD", err)
        self.assertIn(
            "rebase onto origin/main in the lane and run land again", err)
        self.assertEqual(self.ran(), [])

    def test_wrong_branch_checked_out_is_refused_at_step_1(self):
        git(self.lane, "checkout", "-q", "-b", "other-branch")

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed:", err)
        self.assertIn("check out step-1 in the lane", err)
        self.assertEqual(self.ran(), [])

    def test_detached_head_is_refused_at_step_1(self):
        git(self.lane, "checkout", "-q", "--detach", "HEAD")

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed:", err)
        self.assertIn("check out step-1 in the lane", err)
        self.assertEqual(self.ran(), [])

    def test_a_git_fetch_failure_reports_stderr_at_step_1(self):
        git(self.lane, "remote", "set-url", "origin",
            os.path.join(self.home, "nonexistent.git"))

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed: git fetch origin "
                      "failed: fatal: ", err)
        self.assertEqual(self.ran(), [])

    def test_a_git_fetch_failure_with_empty_stderr_reports_status_at_step_1(
            self):
        fake_bin = os.path.join(self.home, "fake-bin")
        os.makedirs(fake_bin, exist_ok=True)
        write(os.path.join(fake_bin, "git"),
              "#!/usr/bin/env python3\n"
              "import subprocess, sys\n"
              "if len(sys.argv) > 1 and sys.argv[1] == 'fetch':\n"
              "    sys.exit(1)\n"
              "res = subprocess.run(['/usr/bin/git', *sys.argv[1:]])\n"
              "sys.exit(res.returncode)\n")
        os.chmod(os.path.join(fake_bin, "git"), 0o755)
        patch = mock.patch.dict(
            os.environ, {"PATH": fake_bin + ":" + os.environ.get("PATH", "")})
        patch.start()
        self.addCleanup(patch.stop)

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed: git fetch origin "
                      "failed: exited with status 1", err)
        self.assertEqual(self.ran(), [])

    def test_a_failing_presubmit_stops_the_sequence(self):
        code, out, err = self.land(fail="presubmit")

        self.assertEqual(code, 1)
        self.assertIn("land: step 3 (presubmit) failed: exited with status 1",
                      err)
        self.assertEqual([call["argv"] for call in self.ran()],
                         [self.PRESUBMIT])
        self.assertNotIn("land: step 4", out)

    def test_a_failing_check_stops_the_sequence(self):
        code, out, err = self.land(fail="check")

        self.assertEqual(code, 1)
        self.assertIn("land: step 4 (check) failed: exited with status 1", err)
        self.assertEqual([call["argv"] for call in self.ran()],
                         [self.PRESUBMIT, self.CHECK])
        self.assertNotIn("land: step 5", out)

    def test_a_branch_that_edits_a_gate_source_lands(self):
        # The gating tools of steps 4 and 5 come from the gate checkout at
        # origin/main, never the branch's, so its own edit of one changes
        # nothing a check would refuse as the branch's copy did (F218, F417).
        commit(self.lane, "tools: agents: merge_lane: the branch's own edit",
               name="tools/agents/merge_lane.py")
        self.review_both()

        code, out, err = self.land()

        self.assertEqual(code, 0, err)
        self.assertNotIn("is not main's", err)
        self.assertNotIn("presubmit already passed through land", err)
        self.assertEqual([call["argv"] for call in self.ran()],
                         [self.PRESUBMIT, self.CHECK, self.MERGE])

    def test_gate_steps_leave_the_lane_checked_out_and_untouched(self):
        # The gate checkout is a worktree of its own: land runs the tools
        # there (refreshing it with git only) and never changes the working
        # lane's branch, whose warm Bazel output base a `git switch` would
        # invalidate. The first land rewrites the tip's message only; a
        # second one (the tip already carries the trailers) moves nothing.
        self.assertEqual(self.land()[0], 0)
        branch = git(self.lane, "symbolic-ref", "--short", "HEAD")
        tip = git(self.lane, "rev-parse", "HEAD")

        code, out, err = self.land()

        self.assertEqual(code, 0, err)
        self.assertEqual(git(self.lane, "symbolic-ref", "--short", "HEAD"),
                         branch)
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"), tip)

    def test_land_never_detaches_the_lane(self):
        code, out, err = self.land()

        self.assertEqual(code, 0, err)
        # The lane stays checked out on its step branch; only the gate
        # checkout is detached, at origin/main.
        self.assertEqual(
            git(self.lane, "symbolic-ref", "--short", "HEAD"), "step-1")
        self.assertEqual(git(self.gate, "rev-parse", "HEAD"),
                         git(self.lane, "rev-parse", "origin/main"))

    def test_the_old_way_past_is_gone(self):
        # A refusal of the gate itself is no bypass instruction: land repeats
        # what the check said and gives no way past it (russ, 2026-11-02:
        # "Why does land give instructions on how to bypass land?"). The
        # check runs main's copy of the gate from <lane>.gate, so a branch
        # that edits a gate source is checked by main's content and no way
        # past is for anybody to name.
        code, out, err = self.land(fail="check", gate=True)

        self.assertEqual(code, 1)
        self.assertIn("land: step 4 (check) failed: exited with status 1", err)
        self.assertIn("is not main's", err)
        for past in ("presubmit already passed through land",
                     "a spare lane", "git switch --detach origin/main",
                     "then the same without --check for the merge",
                     "merge-check.log"):
            self.assertNotIn(past, err)
        for symbol in ("GATE_REFUSAL", "gate_refused", "gate_refusal_advice"):
            self.assertFalse(hasattr(land, symbol))
        # The refusal stops at step 4: the merge never runs.
        self.assertEqual([call["argv"] for call in self.ran()],
                         [self.PRESUBMIT, self.CHECK])
        self.assertNotIn("land: step 5", out)

    def test_another_check_failure_does_not_name_the_way_past(self):
        code, out, err = self.land(fail="check")

        self.assertEqual(code, 1)
        self.assertIn("land: step 4 (check) failed: exited with status 1",
                      err)
        self.assertNotIn("presubmit already passed through land", err)
        self.assertNotIn("then the same without --check for the merge.", err)

    def test_a_failing_merge_stops_at_step_5(self):
        code, out, err = self.land(fail="merge")

        self.assertEqual(code, 1)
        self.assertIn("land: step 5 (merge) failed: exited with status 1", err)
        self.assertEqual([call["argv"] for call in self.ran()],
                         [self.PRESUBMIT, self.CHECK, self.MERGE])
        self.assertNotIn("merged ", out)

    def test_main_moving_during_the_presubmit_is_refused_at_step_5(self):
        code, out, err = self.land(move=True)

        self.assertEqual(code, 1)
        self.assertIn("land: step 5 (merge) failed: main moved: rebase and "
                      "run land again", err)
        self.assertIn(
            "$ git merge-base --is-ancestor origin/main HEAD\n", err)
        # The merge itself never ran: the re-check refused first.
        self.assertEqual([call["argv"] for call in self.ran()],
                         [self.PRESUBMIT, self.CHECK])

    def test_a_failure_shows_the_last_20_lines_of_the_log(self):
        code, out, err = self.land(fail="presubmit", lines=30)

        self.assertEqual(code, 1)
        self.assertIn("land: step 3 (presubmit) failed: ", err)
        self.assertIn("presubmit line 11\n", err)
        self.assertIn("presubmit line 30\n", err)
        self.assertNotIn("presubmit line 10\n", err)
        self.assertEqual([call["argv"] for call in self.ran()],
                         [self.PRESUBMIT])
        # The log itself keeps everything; only the printed tail is cut.
        with open(os.path.join(self.lane, ".review/land-presubmit.log"),
                  encoding="utf-8") as f:
            self.assertIn("presubmit line 1\n", f.read())

    def test_no_review_verdict_is_refused_at_step_2(self):
        self.forget_reviews()
        tip = git(self.lane, "rev-parse", "HEAD")

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 2 (review) failed: no review verdict is "
                      "recorded for tree ", err)
        self.assertIn("docs/rules/process/step-review.md", err)
        self.assertEqual(self.ran(), [])
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"), tip)

    def test_a_fix_or_block_verdict_is_refused_at_step_2(self):
        for number, verdict in enumerate(("FIX", "BLOCK"), 2):
            self.review(verdict=verdict, round_number=str(number))

            code, out, err = self.land()

            self.assertEqual(code, 1)
            self.assertIn("land: step 2 (review) failed: ", err)
            self.assertIn("is %s" % verdict, err)
            self.assertEqual(self.ran(), [])

    def test_no_style_review_is_refused_at_step_2(self):
        # docs/rules/process/step-review.md: every step's diff is reviewed
        # by dcfs-style-reviewer before it merges.
        self.forget_reviews()
        self.review()

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 2 (review) failed: no dcfs-style-reviewer "
                      "verdict", err)
        self.assertEqual(self.ran(), [])

    def test_a_commit_after_the_review_voids_the_verdict(self):
        commit(self.lane, "1.2: a small fix after the review", name="fix")

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 2 (review) failed: no review verdict is "
                      "recorded for tree ", err)
        self.assertEqual(self.ran(), [])

    def test_the_tip_gets_the_trailers_and_keeps_its_tree(self):
        before = git(self.lane, "log", "-1",
                     "--format=%T %P %an %ae %ad %cn %ce", "HEAD")
        subject_and_body = self.message()

        code, out, err = self.land()

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(git(self.lane, "log", "-1",
                             "--format=%T %P %an %ae %ad %cn %ce", "HEAD"),
                         before)
        self.assertEqual(self.message(), subject_and_body + "\n\n" + TRAILERS)
        self.assertIn("land: review: Reviewed-By: claude-opus-5-5 "
                      "(dcfs-reviewer, MERGE)\n", out)
        self.assertEqual([call["argv"] for call in self.ran()],
                         [self.PRESUBMIT, self.CHECK, self.MERGE])

    def test_a_typed_trailer_on_the_tip_is_replaced_by_the_recorded_ones(self):
        git(self.lane, "commit", "-q", "--amend", "-m",
            "1.2: the fake gate\n\n"
            "Reviewed-By: someone (dcfs-reviewer, MERGE)")

        code, out, err = self.land()

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(self.message(),
                         "1.2: the fake gate\n\n" + TRAILERS)

    def test_the_co_authored_by_trailer_stays_last(self):
        # docs/rules/style/commit-body.md: the body ends with it.
        git(self.lane, "commit", "-q", "--amend", "-m",
            "1.2: the fake gate\n\nWhy.\n\n"
            "Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>")

        code, out, err = self.land()

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(self.message(), "1.2: the fake gate\n\nWhy.\n\n"
                         + TRAILERS + "\nCo-Authored-By: Claude Opus 5.5 "
                         "<noreply@anthropic.com>")

    def test_a_tip_whose_trailers_git_misplaces_is_refused_at_step_2(self):
        # A last paragraph of text and a Signed-off-by is git's trailer
        # block, not land's (review_verdict.split_trailer_block).
        git(self.lane, "commit", "-q", "--amend", "-m",
            "1.2: the fake gate\n\nWhy.\nSigned-off-by: t <t@example.com>")
        tip = git(self.lane, "rev-parse", "HEAD")

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 2 (review) failed: git interpret-trailers "
                      "did not put the Reviewed-By trailers", err)
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"), tip)
        self.assertEqual(self.ran(), [])

    def test_landing_again_does_not_rewrite_the_tip(self):
        self.assertEqual(self.land()[0], 0)
        tip = git(self.lane, "rev-parse", "HEAD")

        code, out, err = self.land()

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"), tip)

    def test_a_typed_trailer_on_an_earlier_commit_is_refused(self):
        git(self.lane, "commit", "-q", "--amend", "-m",
            "1.2: the fake gate\n\n"
            "Reviewed-By: someone (dcfs-reviewer, MERGE)")
        typed = git(self.lane, "rev-parse", "HEAD")
        commit(self.lane, "1.2: more", name="more")
        self.review_both()

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 2 (review) failed: commit %s carries "
                      "`Reviewed-By: someone (dcfs-reviewer, MERGE)`" %
                      typed[:12], err)
        self.assertEqual(self.ran(), [])

    def test_a_recorded_trailer_on_an_earlier_commit_stands(self):
        # A tip that land gave its trailers, with a commit on top since.
        self.assertEqual(self.land()[0], 0)
        commit(self.lane, "1.2: more", name="more")
        self.review(role=STYLE)
        self.review(verdict="FIX", round_number="2")
        self.review(verdict="MERGE", round_number="3")

        code, out, err = self.land()

        self.assertEqual((code, err), (0, ""))
        self.assertIn("Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)",
                      self.message("HEAD^"))
        self.assertTrue(self.message().endswith(
            "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, FIX)\n"
            "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)"))

    def test_an_unreadable_record_of_an_earlier_tree_is_no_answer(self):
        # Not "reword the commit": the trailer may be land's own, and the
        # record that backs it is what cannot be read
        # (docs/rules/process/fail-no-answer.md).
        self.assertEqual(self.land()[0], 0)
        earlier = git(self.lane, "rev-parse", "HEAD^{tree}")
        commit(self.lane, "1.2: more", name="more")
        self.review_both()
        write(os.path.join(self.dashboard, "review", earlier,
                           "dcfs-reviewer-1.json"), "not json")
        write(self.calls, "")

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 2 (review) failed: the verdict record ",
                      err)
        self.assertIn("cannot be read", err)
        self.assertNotIn("reword", err)
        self.assertEqual(self.ran(), [])

    def test_a_branch_that_adds_nothing_is_refused_and_main_kept(self):
        git(self.main, "fetch", "-q", self.lane, "step-1")
        git(self.main, "merge", "-q", "--ff-only", "FETCH_HEAD")
        main_tip = git(self.main, "rev-parse", "HEAD")

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 2 (review) failed: the branch adds no "
                      "commit to origin/main", err)
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"), main_tip)
        self.assertEqual(self.ran(), [])

    def test_docstring_does_not_claim_no_bazel(self):
        self.assertNotIn("no Bazel", land.__doc__)

    def test_never_pushes(self):
        remote = os.path.join(self.home, "remote.git")
        git(self.home, "init", "-q", "--bare", "-b", "main", remote)
        git(self.main, "remote", "add", "origin", remote)
        git(self.main, "push", "-q", "origin", "main")
        pushed = git(remote, "rev-parse", "main")

        code, out, err = self.land()

        self.assertEqual(code, 0)
        self.assertIn("merged ", out)
        self.assertEqual(git(remote, "rev-parse", "main"), pushed)


if __name__ == "__main__":
    unittest.main()
