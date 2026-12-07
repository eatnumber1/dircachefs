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

import ast
import fcntl
import io
import json
import os
import random
import re
import shutil
import signal
import sys
import tempfile
import threading
import unittest
from unittest import mock

import lane_fixture
from lane_fixture import commit, git, write
import land
import merge_queue
import review_verdict

STYLE = "dcfs-style-reviewer"
# Where run_merge_lane takes its `check` flag among its positional arguments.
CHECK_ARG = 6
# The trailers of the two MERGEs each test records.
TRAILERS = ("Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)\n"
            "Reviewed-By: claude-opus-5-5 (dcfs-style-reviewer, MERGE)")

# What every fake records of a call: its tool, argv, cwd and interpreter
# flags, and the lane's HEAD and branch at that moment (LAND_FAKE_LANE), so
# that a test sees the lane unchanged at each call, not only at the end.
RECORD = """import json, os, subprocess, sys

def lane(*args):
    run = subprocess.run(["git", "-C", os.environ["LAND_FAKE_LANE"], *args],
                         capture_output=True, text=True)
    return run.stdout.strip()

def record(tool, argv):
    with open(os.environ["LAND_FAKE_CALLS"], "a", encoding="utf-8") as f:
        f.write(json.dumps({
            "tool": tool, "argv": argv, "cwd": os.getcwd(),
            "isolated": sys.flags.isolated,
            "head": lane("rev-parse", "HEAD"),
            "branch": lane("symbolic-ref", "--short", "HEAD")}) + "\\n")
"""

# The fake gate, written into the gate checkout as
# <lane.gate>/tools/agents/bazel_gate.py and, on the branch, into the lane,
# so that the tree stays clean for step 1. It is run exactly as production
# runs it: `python3 -I tools/agents/bazel_gate.py ...` from the gate
# checkout, so its sys.argv[1:] is the step's command after the gate's name.
# Only the presubmit and the builds of the lane run through it: `build`, `info`
# and `cquery` answer as Bazel does, with the paths of LAND_FAKE_OUT.
# `info execution_root` answers too, so that a land which joins a path with it
# finds the guide there and not where the runfiles tree has it.
FAKE_GATE = RECORD + """
argv = sys.argv[1:]
record("bazel_gate", argv)
out = os.environ["LAND_FAKE_OUT"]
if argv[1] == "info":
    print(os.path.join(out, {"bazel-bin": "bin",
                             "execution_root": "exec"}[argv[2]]))
    sys.exit(0)
if argv[1] == "cquery":
    print("external/+http_archive+google_styleguide/cppguide.html")
    sys.exit(0)
if argv[1] == "build":
    sys.exit(1 if os.environ.get("LAND_FAKE_FAIL") == "build" else 0)
for i in range(1, int(os.environ.get("LAND_FAKE_LINES", "0")) + 1):
    print("presubmit line %d" % i)
out = os.environ["LAND_FAKE_OUT"]
counter = os.path.join(out, "moves")
done = 0
if os.path.exists(counter):
    with open(counter, encoding="utf-8") as f:
        done = int(f.read())
if done < int(os.environ.get("LAND_FAKE_MOVE", "0")):
    identity = dict(os.environ, GIT_AUTHOR_NAME="t",
                    GIT_AUTHOR_EMAIL="t@example.com",
                    GIT_COMMITTER_NAME="t",
                    GIT_COMMITTER_EMAIL="t@example.com",
                    GIT_INDEX_FILE=os.path.join(out, "moved.index"))

    def git(*args, stdin=None):
        run = subprocess.run(["git", *args], capture_output=True, text=True,
                             check=True, env=identity, input=stdin)
        return run.stdout.strip()

    # A commit on origin's main while the presubmit runs: a new file, or the
    # file LAND_FAKE_MOVE_PATH, which the branch adds too (a conflict).
    origin = git("config", "remote.origin.url")
    git("-C", origin, "read-tree", "main")
    blob = git("-C", origin, "hash-object", "-w", "--stdin",
               stdin="moved %d\\n" % done)
    git("-C", origin, "update-index", "--add", "--cacheinfo",
        "100644,%s,%s" % (blob, os.environ.get("LAND_FAKE_MOVE_PATH",
                                               "moved-%d" % done)))
    moved = git("-C", origin, "commit-tree", git("-C", origin, "write-tree"),
                "-p", "main", "-m", "moved")
    git("-C", origin, "update-ref", "refs/heads/main", moved)
    with open(counter, "w", encoding="utf-8") as f:
        f.write(str(done + 1))
bad = os.environ.get("LAND_FAKE_BAD_PATH")
if bad and os.path.exists(bad):
    def here(*args):
        return subprocess.check_output(["git", *args], text=True).strip()
    os.makedirs(".review", exist_ok=True)
    status = int(os.environ.get("LAND_FAKE_BAD_STATUS", "3"))
    with open(".review/premerge_failure.json", "w", encoding="utf-8") as f:
        json.dump({"commit": here("rev-parse", "HEAD"),
                   "tree": here("rev-parse", "HEAD^{tree}"), "status": status,
                   "targets": ([] if os.environ.get("LAND_FAKE_NO_TARGET")
                               else ["//pkg:broken"]), "marker": True}, f)
    print("//pkg:broken FAILED")
    sys.exit(status)
sys.exit(1 if os.environ.get("LAND_FAKE_FAIL") == "presubmit" else 0)
"""

# merge_lane.py as plain Python at the gate checkout: it records its call,
# prints what the real one does and fails as the test asks.
FAKE_MERGE_LANE = RECORD + """
argv = sys.argv[1:]
record("merge_lane", argv)
step = "check" if "--check" in argv else "merge"
if os.environ.get("LAND_FAKE_GATE") and step == "check":
    # merge_lane.check_gate_source: NoAnswer, exit NO_ANSWER_STATUS (3).
    print("merge_lane.py is not main's: a gating check runs from main's "
          "code, never from the branch's (F218)", file=sys.stderr)
    sys.exit(3)
refused = os.environ.get("LAND_FAKE_CHECK_REFUSE_LANE")
if refused and step == "check" and "--batch-record" in argv:
    with open(argv[argv.index("--batch-record") + 1], encoding="utf-8") as f:
        lanes = [m["lane"] for m in json.load(f)["members"]]
    if refused in lanes:
        status = int(os.environ.get("LAND_FAKE_CHECK_STATUS", "1"))
        if status == 4:  # merge_lane.DRIFT_STATUS: the member moved
            subprocess.run(
                ["git", "-c", "user.name=t", "-c", "user.email=t@t", "-C",
                 os.path.join(os.path.dirname(os.getcwd()), "lane-" + refused),
                 "commit", "--amend", "--quiet", "--allow-empty", "-m",
                 "drifted"], check=True)
        print("merge_lane: commit subjects refuse lane-" + refused,
              file=sys.stderr)
        sys.exit(status)
if os.environ.get("LAND_FAKE_GRANDCHILD") and step == "check":
    # A process that outlives the land (F587: the merge child), with no
    # pipe or lock of the land's.
    # It blocks reading a FIFO the test holds open, so no timer ends it.
    child = subprocess.Popen(
        [sys.executable, "-c", "import sys; open(sys.argv[1]).read()",
         os.environ["LAND_FAKE_GRANDCHILD"] + ".fifo"],
        start_new_session=True, stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    with open(os.environ["LAND_FAKE_GRANDCHILD"], "w",
              encoding="utf-8") as f:
        f.write(str(child.pid))
if step == "merge":
    if os.environ.get("LAND_FAKE_REAL_MERGE"):
        repo = argv[argv.index("--batch-repo") + 1]
        branch = argv[argv.index("--branch") + 1]
        main = os.environ["LAND_FAKE_MAIN"]
        subprocess.run(["git", "-C", main, "fetch", "--quiet", repo,
                        "refs/heads/" + branch], check=True)
        subprocess.run(["git", "-C", main, "merge", "--quiet", "--ff-only",
                        "FETCH_HEAD"], check=True)
    print("merged %s of lane-%s into main: aaaaaaaa..bbbbbbbb (2 commits)"
          % (argv[argv.index("--branch") + 1],
             argv[argv.index("--lane") + 1]))
sys.exit(1 if os.environ.get("LAND_FAKE_FAIL") == step else 0)
"""

# The lane's own merge_lane.py, as the branch carries it: land must never run
# it, so it fails loudly.
LANE_MERGE_LANE = """import sys
sys.exit("the lane's own merge_lane.py ran: land runs main's, from the gate")
"""


def started_text(sources, name):
    return sources[name].decode("utf-8")


class QueueStateTest(unittest.TestCase):
    """Pure transitions of formal/merge_queue.tla, bug controls included.

    Also retip, which is outside the model.
    """

    def queue(self, count=4):
        state = merge_queue.QueueState(batch_size=4)
        for number in range(count):
            state.enqueue(str(number), "step-" + str(number),
                          "tip-" + str(number))
        return state

    def test_enqueue_is_fifo_and_duplicate_does_not_jump_queue(self):
        # Enqueue: a reviewed identity joins once, at the tail.
        state = self.queue()
        state.enqueue("1", "step-1", "tip-1")
        self.assertEqual([entry["lane"] for entry in state.waiting],
                         ["0", "1", "2", "3"])
        self.assertEqual(state.start_test("main")["members"], state.waiting)

    def test_shrink_limits_the_next_test_between_tests(self):
        state = self.queue()
        state.shrink(2)
        self.assertEqual(len(state.start_test("main")["members"]), 2)
        state = self.queue()
        state.shrink(3)
        state.shrink(9)
        self.assertEqual(state.limit, 3)

    def test_shrink_refuses_a_test_in_flight(self):
        state = self.queue()
        state.start_test("main")
        with self.assertRaisesRegex(ValueError, "test already in flight"):
            state.shrink(1)
        self.assertEqual(state.limit, 4)
        merge_queue.QueueState.from_record(state.record())

    def test_shrink_refuses_a_size_that_is_no_positive_integer(self):
        for size in (0, -1, 1.5, "2", None, True):
            with self.subTest(size=size):
                state = self.queue()
                with self.assertRaisesRegex(ValueError, "positive integer"):
                    state.shrink(size)
                self.assertEqual(state.limit, 4)

    def test_ejection_history_is_bounded(self):
        state = merge_queue.QueueState(1)
        for number in range(256):
            state.enqueue("1", "branch", "tip-" + str(number))
            run = state.start_test("base")
            state.apply(run, "base", False, "//pkg:broken")
        self.assertLessEqual(len(state.ejected), 128)
        restored = merge_queue.QueueState.from_record(state.record())
        self.assertEqual(restored.ejected, state.ejected)

    def test_ejection_retention_is_derived_from_the_configured_batch_size(self):
        for batch_size in (1, 3, 4):
            with self.subTest(batch_size=batch_size):
                state = merge_queue.QueueState(batch_size)
                for number in range(2 * batch_size):
                    state.enqueue("1", "branch", "tip-" + str(number))
                    state.apply(state.start_test("base"), "base", False,
                                "//pkg:broken")
                self.assertEqual(len(state.ejected), batch_size)
                record = state.record()
                record["ejected"] += [dict(state.ejected[0], tip="older")]
                self.assertEqual(len(merge_queue.QueueState.from_record(
                    record).ejected), batch_size)

    def test_batch_choice_is_bounded_and_empty_queue_has_no_test(self):
        state = self.queue(0)
        self.assertIsNone(state.start_test("main"))
        for number in range(6):
            state.enqueue(str(number), "branch" + str(number), str(number))
        self.assertEqual(len(state.start_test("main")["members"]), 4)
        with self.assertRaisesRegex(ValueError, "test already in flight"):
            state.start_test("main")

    def test_split_tests_head_half_and_pass_lands_only_that_half(self):
        # Reject/Apply: the halfLandsWhole and ejectBatch controls must fail.
        state = self.queue()
        whole = state.start_test("main")
        self.assertEqual(state.apply(whole, "main", False), "split")
        half = state.start_test("main")
        self.assertEqual(len(half["members"]), 2)
        self.assertEqual(state.apply(half, "main", True), "landed")
        self.assertEqual([entry["lane"] for entry in state.waiting], ["2", "3"])
        self.assertEqual(len(state.start_test("new-main")["members"]), 2)

    def test_odd_split_rounds_up_then_single_failure_ejects_only_head(self):
        state = self.queue(3)
        state.apply(state.start_test("main"), "main", False)
        self.assertEqual(len(state.start_test("main")["members"]), 2)
        state.apply(state.current, "main", False)
        single = state.start_test("main")
        self.assertEqual(len(single["members"]), 1)
        self.assertEqual(state.apply(single, "main", False,
                                     "//pkg:broken"), "ejected")
        self.assertEqual(state.ejected[0]["target"], "//pkg:broken")
        self.assertEqual([entry["lane"] for entry in state.waiting], ["1", "2"])
        self.assertEqual(state.limit, 4)

    def test_main_move_drops_pass_and_old_result_cannot_answer_retest(self):
        # Invalidate/Matches: noRetest and stalePass controls must fail.
        state = self.queue()
        old = state.start_test("old-main")
        self.assertEqual(state.apply(old, "new-main", True), "invalidated")
        new = state.start_test("new-main")
        self.assertEqual(state.apply(old, "new-main", True), "dropped")
        self.assertEqual(state.current, new)
        self.assertEqual(len(state.waiting), 4)

    def test_changed_member_invalidates_and_requires_new_review(self):
        state = self.queue()
        old = state.start_test("main")
        self.assertTrue(state.invalidate("main", {"1": "unreviewed-tip"}))
        self.assertIsNone(state.current)
        self.assertEqual([entry["lane"] for entry in state.waiting],
                         ["0", "2", "3"])
        self.assertEqual(state.apply(old, "main", True), "dropped")

    def test_restart_preserves_fifo_but_forgets_inflight_and_split_level(self):
        # Restart: neither an abandoned result nor a split is a durable pass.
        state = self.queue()
        state.apply(state.start_test("main"), "main", False)
        state.start_test("main")
        restored = merge_queue.QueueState.from_record(state.record())
        restored.restart()
        self.assertEqual(restored.waiting, state.waiting)
        self.assertIsNone(restored.current)
        self.assertEqual(len(restored.start_test("main")["members"]), 4)

    def test_records_and_test_snapshots_do_not_alias_live_state(self):
        state = self.queue()
        run = state.start_test("main")
        record = state.record()
        run["members"][0]["tip"] = "tampered"
        record["waiting"].clear()
        self.assertEqual(len(state.waiting), 4)
        self.assertEqual(state.current["members"][0]["tip"], "tip-0")
        restored = merge_queue.QueueState.from_record(state.record())
        restored.waiting[0]["tip"] = "other"
        self.assertEqual(state.waiting[0]["tip"], "tip-0")

    def test_singleton_without_named_target_is_not_ejected(self):
        state = self.queue(1)
        run = state.start_test("main")
        with self.assertRaisesRegex(ValueError, "needs the failing target"):
            state.apply(run, "main", False)
        self.assertEqual(len(state.waiting), 1)
        self.assertEqual(state.current, run)

    def test_unchanged_inputs_do_not_invalidate_current_run(self):
        state = self.queue()
        run = state.start_test("main")
        self.assertFalse(state.invalidate("main", {"0": "tip-0"}))
        self.assertEqual(state.current, run)

    def test_changed_waiting_tail_does_not_discard_current_test(self):
        state = self.queue(1)
        run = state.start_test("main")
        state.enqueue("tail", "step-tail", "reviewed-tail")
        self.assertTrue(state.invalidate("main", {"tail": "changed"}))
        self.assertEqual(state.current, run)
        self.assertEqual(state.apply(run, "main", True), "landed")

    def test_invalid_base_is_refused_without_mutating_state(self):
        for base in (None, "", 1, True, ["main"]):
            state = self.queue(1)
            before = state.record()
            with self.subTest(base=base), self.assertRaisesRegex(
                    ValueError, "base must be a nonempty string"):
                state.start_test(base)
            self.assertEqual(state.record(), before)

    def test_nonstring_failure_target_is_refused_without_mutating_state(self):
        for target in (1, True, ["//pkg:failed"], {"target": "//pkg:failed"}):
            state = self.queue(1)
            run = state.start_test("main")
            before = state.record()
            with self.subTest(target=target), self.assertRaisesRegex(
                    ValueError, "needs the failing target"):
                state.apply(run, "main", False, target)
            self.assertEqual(state.record(), before)

    def test_queued_identity_change_requires_explicit_invalidation(self):
        state = self.queue()
        with self.assertRaisesRegex(ValueError, "invalidate first"):
            state.enqueue("0", "step-0", "changed-tip")
        self.assertEqual(state.waiting[0]["tip"], "tip-0")

    def test_other_lane_cannot_duplicate_a_branch_or_tip(self):
        for branch, tip in (("step-0", "different"), ("different", "tip-0")):
            state = self.queue(1)
            before = state.record()
            with self.subTest(branch=branch), self.assertRaisesRegex(
                    ValueError, "duplicate queued branch or tip"):
                state.enqueue("another-lane", branch, tip)
            self.assertEqual(state.record(), before)

    def test_ejected_tip_needs_a_new_reviewed_commit(self):
        state = self.queue(1)
        state.apply(state.start_test("main"), "main", False, "//pkg:bad")
        before = state.record()
        with self.assertRaisesRegex(ValueError, "tip was already ejected"):
            state.enqueue("other", "other-branch", "tip-0")
        self.assertEqual(state.record(), before)
        state.enqueue("0", "step-0", "new-reviewed-tip")
        self.assertEqual(state.waiting[0]["tip"], "new-reviewed-tip")

    def test_an_ejected_entry_follows_its_commit_to_a_new_id(self):
        # F1360: land rewrites an ejected tip without its trailers; the
        # same change under its new id is still the ejected one.
        state = self.queue(1)
        state.apply(state.start_test("main"), "main", False, "//pkg:bad")
        state.retip("tip-0", "tip-0-rewritten")
        state.retip("no-such-tip", "other")
        self.assertEqual([entry["tip"] for entry in state.ejected],
                         ["tip-0-rewritten"])
        with self.assertRaisesRegex(ValueError, "tip was already ejected"):
            state.enqueue("0", "step-0", "tip-0-rewritten")
        with self.assertRaisesRegex(ValueError, "nonempty"):
            state.retip("tip-0-rewritten", "")

    def test_invalid_invalidation_inputs_preserve_the_test(self):
        for base, tips in ((None, {}), ("", {}), (1, {}),
                           ("main", []), ("main", ""), ("main", 0)):
            state = self.queue(1)
            state.start_test("main")
            before = state.record()
            with self.subTest(base=base, tips=tips), self.assertRaises(
                    ValueError):
                state.invalidate(base, tips)
            self.assertEqual(state.record(), before)

    def test_apply_requires_a_base_and_boolean_verdict_without_contradiction(
            self):
        for base, passed, target in (("", True, None), (None, False, None),
                                     ("main", "fail", None),
                                     ("main", 1, None),
                                     ("main", True, "//pkg:bad")):
            state = self.queue(1)
            run = state.start_test("main")
            before = state.record()
            with self.subTest(base=base, passed=passed), self.assertRaises(
                    ValueError):
                state.apply(run, base, passed, target)
            self.assertEqual(state.record(), before)

    def test_evicted_split_prefix_resets_full_batch_size(self):
        state = self.queue()
        state.apply(state.start_test("main"), "main", False)
        self.assertEqual(state.limit, 2)
        state.invalidate("main", {"0": "changed"})
        self.assertEqual(state.limit, state.batch_size)
        state.apply(state.start_test("main"), "main", False)
        state.invalidate("main", {str(n): "changed" for n in range(4)})
        self.assertEqual(state.waiting, [])
        self.assertEqual(state.limit, state.batch_size)

    def test_invalid_size_and_corrupt_records_are_refused(self):
        for size in (0, -1, True, "4", None):
            with self.subTest(size=size), self.assertRaises(ValueError):
                merge_queue.QueueState(size)
        good = self.queue().record()
        corrupt = [None, {}, dict(good, version=2), dict(good, limit=0),
                   dict(good, limit=True), dict(good, waiting={}),
                   dict(good, waiting=[{}]),
                   dict(good, waiting=[good["waiting"][0]] * 2),
                   dict(good, current={"base": "main", "members": []}),
                   dict(good, ejected={}), dict(good, ejected=[{}])]
        for record in corrupt:
            with self.subTest(record=record), self.assertRaises(ValueError):
                merge_queue.QueueState.from_record(record)


class QueuePersistenceTest(lane_fixture.LaneFixture):
    """Queue transactions use the dashboard lock, as red_main.json does."""

    def test_receipt_writes_and_pruning_exclude_other_writers(self):
        os.makedirs(self.dashboard, exist_ok=True)
        write_json = land.premerge.write_json

        def observe(path, record):
            with open(self.env.path("merge_queue.results.lock"), "a",
                      encoding="utf-8") as handle:
                with self.assertRaises(BlockingIOError):
                    fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return write_json(path, record)

        with mock.patch.object(land.premerge, "write_json", observe):
            land.queue_outcome(self.env, {"tip": "a" * 40}, {"ok": True})

    def test_receipt_storage_is_bounded(self):
        for number in range(256):
            land.queue_outcome(self.env, {"tip": "%040x" % number},
                               {"ok": True})
        directory = self.env.path("merge_queue_results")
        self.assertLessEqual(len(os.listdir(directory)), 128)
        self.assertTrue(land.queue_outcome(
            self.env, {"tip": "%040x" % 255})["ok"])

    def test_receipts_retain_the_maximum_completed_batch(self):
        count = 2 * land.QUEUE_BATCH_SIZE
        for number in range(count):
            land.queue_outcome(self.env, {"tip": "%040x" % number},
                               {"ok": True})
        receipts = [name for name in os.listdir(
            self.env.path("merge_queue_results")) if name.endswith(".json")]
        self.assertEqual(len(receipts), land.QUEUE_BATCH_SIZE)
        for number in range(count - land.QUEUE_BATCH_SIZE, count):
            self.assertTrue(land.queue_outcome(
                self.env, {"tip": "%040x" % number})["ok"])

    def test_admissions_survive_transactions_without_reordering(self):
        with land.queue_transaction(self.env, batch_size=4) as state:
            state.enqueue("1", "step-1", "reviewed-1")
        with land.queue_transaction(self.env, batch_size=4) as state:
            state.enqueue("2", "step-2", "reviewed-2")
            state.start_test("main")
        path = self.env.path("merge_queue.json")
        with open(path, encoding="utf-8") as source:
            self.assertEqual(json.load(source)["current"]["base"], "main")
        with land.queue_transaction(self.env, batch_size=4) as state:
            self.assertEqual([entry["lane"] for entry in state.waiting],
                             ["1", "2"])
            self.assertIsNotNone(state.current)

    def test_enqueue_during_partial_batch_survives_reload(self):
        # Enqueue is enabled during Testing in formal/merge_queue.tla.
        with land.queue_transaction(self.env, batch_size=4) as state:
            state.enqueue("1", "step-1", "reviewed-1")
            run = state.start_test("main")
        with land.queue_transaction(self.env, batch_size=4) as state:
            state.enqueue("2", "step-2", "reviewed-2")
        with land.queue_transaction(self.env, batch_size=4) as state:
            self.assertEqual(state.current, run)
            self.assertEqual(len(state.waiting), 2)

    def test_existing_record_does_not_hide_invalid_or_changed_batch_size(self):
        with land.queue_transaction(self.env, batch_size=4) as state:
            state.enqueue("1", "step-1", "reviewed-1")
        for size in (None, 0, True, 3):
            with self.subTest(size=size), self.assertRaises(ValueError):
                with land.queue_transaction(self.env, batch_size=size):
                    self.fail("invalid or inconsistent batch size admitted")
        with land.queue_transaction(self.env, batch_size=4) as state:
            self.assertEqual(len(state.waiting), 1)

    def test_failed_transaction_does_not_replace_durable_state(self):
        with land.queue_transaction(self.env, batch_size=4) as state:
            state.enqueue("1", "step-1", "reviewed-1")
        with self.assertRaisesRegex(RuntimeError, "interrupted"):
            with land.queue_transaction(self.env, batch_size=4) as state:
                state.enqueue("2", "step-2", "reviewed-2")
                raise RuntimeError("interrupted")
        with land.queue_transaction(self.env, batch_size=4) as state:
            self.assertEqual([entry["lane"] for entry in state.waiting], ["1"])

    def test_corrupt_file_is_not_treated_as_empty(self):
        path = self.env.path("merge_queue.json")
        write(path, "not JSON")
        with self.assertRaises(ValueError):
            with land.queue_transaction(self.env, batch_size=4):
                self.fail("corrupt state was admitted")
        with open(path, encoding="utf-8") as source:
            self.assertEqual(source.read(), "not JSON")


class HandedOver(Exception):
    """The fake exec: the process image is gone, nothing after it runs."""


class LandFixture(lane_fixture.LaneFixture):
    """A lane on step-1 whose checkout keeps the fake gate for cleanliness,
    and whose persistent gate checkout (<lane>.gate, the worktree the foreman
    makes and land runs every tool from) carries it for land's gated steps."""

    def setUp(self):
        super().setUp()
        git(self.lane, "checkout", "-q", "-b", "step-1")
        write(os.path.join(self.lane, "tools/agents/bazel_gate.py"), FAKE_GATE)
        write(os.path.join(self.lane, "tools/agents/merge_lane.py"),
              LANE_MERGE_LANE)
        write(os.path.join(self.lane, ".gitignore"), "/.review/\n")
        git(self.lane, "add", "-A")
        git(self.lane, "commit", "-q", "-m", "1.2: the fake gate")
        # foreman.py prepare_gate_checkout makes the checkout; the fake, the
        # copy land's commands name, goes beside it.
        self.gate = self.lane + ".gate"
        git(self.lane, "worktree", "add", "-q", "--detach", self.gate,
            "origin/main")
        self.write_fakes()
        self.make_queue_tree()

    def make_queue_tree(self):
        """The reserved lane-200 as production has it: a standalone clone of
        main (its own repository), with the gate worktree it makes."""
        tree = os.path.join(self.env.lanes_root, land.QUEUE_TREE)
        git(self.home, "clone", "--quiet", self.main, tree)
        git(tree, "worktree", "add", "--quiet", "--detach",
            land.gate_dir(tree), "origin/main")
        self.write_fakes(land.gate_dir(tree), patch_land=False)

    def write_fakes(self, gate=None, patch_land=True):
        """The fakes land's commands name, untracked in the gate checkout so
        that moving it to origin/main leaves them."""
        gate = gate or self.gate
        write(os.path.join(gate, "tools/agents/bazel_gate.py"),
              FAKE_GATE)
        write(os.path.join(gate, "tools/agents/merge_lane.py"),
              FAKE_MERGE_LANE)
        # Main's land.py and review_verdict.py are the ones under test, and
        # land runs as the gate checkout's copy of them (F474): the hand-over
        # tests move it back into the lane.
        tools = os.path.dirname(os.path.abspath(land.__file__))
        for name in land.SELF_FILES:
            with open(os.path.join(tools, name), "rb") as f:
                write(os.path.join(gate, "tools/agents", name),
                      f.read().decode("utf-8"))
        if not patch_land:
            return
        patch = mock.patch.object(land, "__file__", os.path.join(
            self.gate, "tools/agents/land.py"))
        patch.start()
        self.addCleanup(patch.stop)


class SelfFilesTest(unittest.TestCase):
    """SELF_FILES is every module of tools/agents that land loads (F474):
    a module it misses lands a branch that changes it under the branch's
    own copy."""

    def test_self_files_are_the_local_modules_land_loads(self):
        tools = os.path.dirname(os.path.abspath(land.__file__))
        loaded, todo = set(), ["land"]
        while todo:
            name = todo.pop()
            path = os.path.join(tools, name + ".py")
            if (name in loaded
                    or name.split(".")[0] in sys.stdlib_module_names):
                continue
            # Not the standard library, so a module of tools/agents: one
            # missing from the runfiles would leave SELF_FILES short.
            self.assertTrue(os.path.isfile(path), "%s is no file beside "
                            "land.py: add its library to land's deps" % name)
            loaded.add(name)
            with open(path, encoding="utf-8") as f:
                tree = ast.parse(f.read())
            for node in ast.walk(tree):
                if isinstance(node, ast.Import):
                    todo += [alias.name for alias in node.names]
                elif isinstance(node, ast.ImportFrom) and node.module:
                    todo.append(node.module)

        self.assertEqual(sorted(name + ".py" for name in loaded),
                         sorted(land.SELF_FILES))


class LandTest(LandFixture):

    def setUp(self):
        super().setUp()
        self.calls = os.path.join(self.home, "calls.jsonl")
        write(self.calls, "")
        # What the fake Bazel's `info` and `cquery` point at: the runfiles
        # tree of a built //tools/agents:merge_lane, laid out as Bazel lays
        # it out (the manifest of lane-11's real build: _main/tools/test_graph,
        # _main/tools/test_list and +http_archive+google_styleguide/
        # cppguide.html, the cquery answer without its `external/`).
        self.out = os.path.join(self.home, "bazel-out")
        self.runfiles = os.path.join(
            self.out, "bin/tools/agents/merge_lane.runfiles")
        self.graph = os.path.join(self.runfiles, "_main/tools/test_graph")
        self.tests = os.path.join(self.runfiles, "_main/tools/test_list")
        self.pinned = os.path.join(
            self.runfiles, "+http_archive+google_styleguide/cppguide.html")
        for path in (self.graph, self.tests, self.pinned):
            write(path, "x\n")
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

    def land(self, fail=None, move=0, lines=0, lane="3", gate=False,
             move_path=None, grandchild=None, dry_run=False, real_merge=False,
             bad_path=None, branch="step-1", bad_status=None,
             refuse_lane=None):
        wanted = {"LAND_FAKE_CALLS": self.calls, "LAND_FAKE_OUT": self.out,
                  "LAND_FAKE_LANE": self.lane, "LAND_FAKE_FAIL": "",
                  "LAND_FAKE_BAD_PATH": ""}
        if fail:
            wanted["LAND_FAKE_FAIL"] = fail
        if move:
            wanted["LAND_FAKE_MOVE"] = str(move)
        if move_path:
            wanted["LAND_FAKE_MOVE_PATH"] = move_path
        if lines:
            wanted["LAND_FAKE_LINES"] = str(lines)
        if gate:
            wanted["LAND_FAKE_GATE"] = "1"
        if grandchild:
            wanted["LAND_FAKE_GRANDCHILD"] = grandchild
        if real_merge:
            wanted["LAND_FAKE_REAL_MERGE"] = "1"
            wanted["LAND_FAKE_MAIN"] = self.main
        if bad_path is not None:
            wanted["LAND_FAKE_BAD_PATH"] = bad_path
        if bad_status is not None:
            wanted["LAND_FAKE_BAD_STATUS"] = str(bad_status)
        if refuse_lane is not None:
            wanted["LAND_FAKE_CHECK_REFUSE_LANE"] = refuse_lane
        patch = mock.patch.dict(os.environ, wanted)
        patch.start()
        self.addCleanup(patch.stop)
        out, err = io.StringIO(), io.StringIO()
        self.execs = []
        # Another lane's land is started from that lane's own gate checkout.
        entry = (land.__file__ if lane == "3" else os.path.join(
            land.gate_dir(os.path.join(self.env.lanes_root, "lane-" + lane)),
            "tools/agents/land.py"))
        try:
            with mock.patch.object(land, "__file__", entry):
                code = land.main(["--lane", lane, "--branch", branch]
                                 + (["--dry-run"] if dry_run else []),
                                 env=self.env, stdout=out, stderr=err,
                                 reexec=self.reexec)
        except HandedOver:
            code = 0
        return code, out.getvalue(), err.getvalue()

    def reexec(self, *argv):
        """os.execvp, which never returns: record the call and stop."""
        self.execs.append(argv)
        raise HandedOver()

    def calls_of(self, tool=None):
        with open(self.calls, encoding="utf-8") as f:
            calls = [json.loads(line) for line in f]
        return [c for c in calls if tool is None or c["tool"] == tool]

    def ran(self):
        """The presubmit and the merge_lane calls, in order: the commands of
        the steps (the builds that feed merge_lane are in calls_of)."""
        return [c for c in self.calls_of()
                if c["tool"] == "merge_lane" or c["argv"][1] == "test"]

    # The steps' commands, as the land spec spells them. The presubmit goes
    # through main's bazel_gate.py in the lane (its warm Bazel base); the
    # builds that feed merge_lane do too; merge_lane runs as plain Python from
    # the gate checkout (main's tip), with the flags `bazel run` would give.
    PRESUBMIT = ["bazel", "test", "--config=presubmit", "//...",
                 "--ui_event_filters=+info,+stdout,+stderr,+fail",
                 "--test_output=errors"]
    BUILD = ["bazel", "build", "//tools/agents:merge_lane"]

    def merge_lane_argv(self, check):
        return ([*(["--check"] if check else []), "--lane", "3", "--branch",
                 "step-1", "--test-graph", self.graph, "--test-list",
                 self.tests, "--pinned-file", self.pinned,
                 "--batch-record", os.path.join(
                     self.lane, ".review/merge_queue.batch.json"),
                 "--batch-repo", self.lane])

    @property
    def CHECK(self):
        return self.merge_lane_argv(True)

    @property
    def MERGE(self):
        return self.merge_lane_argv(False)

    HEADER = "id\tdate\towner\ttrigger\twhat\tstatus\n"

    def followup_rows(self, main_ids, branch_ids, edited=()):
        """main has the followups rows `main_ids`; the branch (rebased onto
        it, reviewed) adds the rows `branch_ids` and edits those `edited`."""
        def rows(ids, what):
            return "".join("%s\t2026-11-08\tx\ty\t%s\topen\n" % (i, what)
                           for i in ids)
        path = os.path.join(self.main, "docs/plan/followups.tsv")
        write(path, self.HEADER + rows(main_ids, "z"))
        git(self.main, "add", "-A")
        git(self.main, "commit", "-q", "-m", "1.3: rows")
        git(self.lane, "fetch", "-q", "origin")
        git(self.lane, "rebase", "-q", "origin/main")
        write(os.path.join(self.lane, "docs/plan/followups.tsv"),
              self.HEADER + rows([i for i in main_ids if i not in edited],
                                 "z") + rows(edited, "changed") +
              rows(branch_ids, "new"))
        git(self.lane, "add", "-A")
        git(self.lane, "commit", "-q", "--allow-empty", "-m", "1.4: rows")
        self.review_both()

    def issue(self, *numbers):
        write(os.path.join(self.dashboard, "f_numbers.issued"),
              "".join(n + "\n" for n in numbers))

    def test_a_new_followups_row_must_have_an_issued_number(self):
        # F524: most authors took main's maximum plus one. The allocator's
        # file is the register.
        self.followup_rows(["F5"], ["F6"])

        code, _, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed:", err)
        self.assertIn("F6", err)
        self.assertIn("f-number allocate", err)
        self.assertEqual(self.ran(), [])

    def test_a_new_followups_row_with_an_issued_number_lands(self):
        self.followup_rows(["F5"], ["F6"])
        self.issue("F6")

        code, _, err = self.land()

        self.assertEqual((code, err), (0, ""))

    def test_a_followups_row_whose_number_main_has_is_refused(self):
        # Two branches took F6; the one that lands second has it twice
        # after the rebase (the union merge driver keeps both rows).
        self.followup_rows(["F5", "F6"], ["F6"])
        self.issue("F6")

        code, _, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("F6 is on two rows", err)
        self.assertEqual(self.ran(), [])

    def fail_show(self, rev):
        """git show of `rev`:followups.tsv fails, as a damaged repository
        would; every other git command is the real one."""
        real = land.run_git

        def run_git(lane_dir, log_path, mode, *args, **kwargs):
            if args[:1] == ("show",) and args[1].startswith(rev + ":"):
                return real(lane_dir, log_path, mode, "show", "no-such-rev:x",
                            **kwargs)
            return real(lane_dir, log_path, mode, *args, **kwargs)
        patch = mock.patch.object(land, "run_git", run_git)
        patch.start()
        self.addCleanup(patch.stop)

    def test_a_failed_git_ls_tree_is_a_refusal_naming_git(self):
        self.followup_rows(["F5"], ["F6"])
        self.issue("F6")
        real = land.run_git

        def run_git(lane_dir, log_path, mode, *args, **kwargs):
            if args[:1] == ("ls-tree",):
                return real(lane_dir, log_path, mode, "ls-tree", "no-such-rev",
                            **kwargs)
            return real(lane_dir, log_path, mode, *args, **kwargs)
        patch = mock.patch.object(land, "run_git", run_git)
        patch.start()
        self.addCleanup(patch.stop)

        code, _, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("git ls-tree", err)

    def test_a_register_that_is_no_utf8_is_a_refusal(self):
        self.followup_rows(["F5"], ["F6"])
        with open(os.path.join(self.dashboard, "f_numbers.issued"),
                  "wb") as f:
            f.write(b"F6\n\xff\xfe\n")

        code, _, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("f_numbers.issued", err)
        self.assertNotIn("Traceback", err)

    def test_a_failed_git_show_of_head_is_a_refusal_not_no_rows(self):
        self.followup_rows(["F5"], ["F6"])
        self.issue("F6")
        self.fail_show("HEAD")

        code, _, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed:", err)
        self.assertIn("git show HEAD", err)

    def test_a_failed_git_show_of_main_is_a_refusal_not_not_issued(self):
        self.followup_rows(["F5"], ["F6"])
        self.issue("F6")
        self.fail_show("origin/main")

        code, _, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("git show origin/main", err)
        self.assertNotIn("was not issued", err)

    def test_a_branch_that_deletes_the_followups_file_is_refused(self):
        self.followup_rows(["F5"], ["F6"])
        self.issue("F6")
        git(self.lane, "rm", "-q", "docs/plan/followups.tsv")
        git(self.lane, "commit", "-q", "-m", "1.4: delete the ledger")
        self.review_both()

        code, _, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("deletes", err)
        self.assertEqual(self.ran(), [])

    def review_files(self, main_names, branch_names):
        """main has the review files `main_names`
        (docs/plan/review-findings/<step>/<file>); the branch, rebased onto
        it and reviewed, has exactly `branch_names`."""
        def put(root, names):
            for name in names:
                write(os.path.join(root, "docs/plan/review-findings", name),
                      "2026-11-14\t1.3\t1\tr\tnit\tc\t-\tf\ts\tno\t\n")
        put(self.main, main_names)
        git(self.main, "add", "-A")
        git(self.main, "commit", "-q", "-m", "1.3: reviews")
        git(self.lane, "fetch", "-q", "origin")
        git(self.lane, "rebase", "-q", "origin/main")
        for name in main_names:
            if name not in branch_names:
                git(self.lane, "rm", "-q",
                    "docs/plan/review-findings/" + name)
        put(self.lane, [n for n in branch_names if n not in main_names])
        git(self.lane, "add", "-A")
        git(self.lane, "commit", "-q", "--allow-empty", "-m", "1.4: reviews")
        self.review_both()

    def test_a_branch_that_deletes_a_review_file_is_refused(self):
        # F854: a stale copy of the findings must not drop a review of main.
        self.review_files(["1.1/a-1.tsv", "1.2/a-1.tsv"], ["1.1/a-1.tsv"])

        code, _, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed:", err)
        self.assertIn("1.2/a-1.tsv", err)
        self.assertEqual(self.ran(), [])

    def test_a_branch_with_the_single_findings_file_is_refused(self):
        self.review_files(["1.1/a-1.tsv"], ["1.1/a-1.tsv"])
        write(os.path.join(self.lane, "docs/plan/review-findings.tsv"), "x\n")
        git(self.lane, "add", "-A")
        git(self.lane, "commit", "-q", "-m", "1.5: the old file back")
        self.review_both()

        code, _, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("docs/plan/review-findings.tsv", err)
        self.assertIn("one file per review", err)
        # origin/main's directory is full, so migrate would refuse and
        # write the rows twice: the way out is main's deletion and add.
        self.assertIn("git rm docs/plan/review-findings.tsv", err)
        self.assertIn("review_findings.py add", err)
        self.assertNotIn("migrate", err)
        self.assertEqual(self.ran(), [])

    def test_a_branch_that_adds_a_review_file_lands(self):
        self.review_files(["1.1/a-1.tsv"], ["1.1/a-1.tsv", "1.4/a-1.tsv"])

        code, _, err = self.land()

        self.assertEqual((code, err), (0, ""))

    def test_a_dry_run_reports_what_step_1_refuses(self):
        # F867: the checks of main's land that need no review, run before
        # one is asked for: a step-1 refusal (lost followups rows), found
        # before any review.
        self.followup_rows(["F5"], ["F6"])
        self.issue("F6")
        git(self.lane, "rm", "-q", "docs/plan/followups.tsv")
        git(self.lane, "commit", "-q", "-m", "1.4: delete the ledger")
        tip = git(self.lane, "rev-parse", "HEAD")

        code, out, err = self.land(dry_run=True)

        self.assertEqual(code, 1)
        self.assertIn("deletes", err)
        self.assertEqual(self.ran(), [])
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"), tip)

    def test_a_dry_run_of_a_clean_branch_changes_nothing(self):
        self.forget_reviews()
        tip = git(self.lane, "rev-parse", "HEAD")

        code, out, err = self.land(dry_run=True)

        self.assertEqual((code, err), (0, ""))
        self.assertIn("dry run", out)
        self.assertEqual(self.ran(), [])
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"), tip)
        # land_lock prints how long it held the lock, on every pass through
        # it: a dry run never takes it.
        self.assertNotIn("land lock", out)

    def test_a_dry_run_refuses_a_moved_main_and_does_not_regate(self):
        # Dry run changes nothing: a main that moved is a refusal, not the
        # rebase and the hand over a land answers it with.
        write(os.path.join(self.main, "later.txt"), "x\n")
        git(self.main, "add", "-A")
        git(self.main, "commit", "-q", "-m", "1.3: main moves")
        tip = git(self.lane, "rev-parse", "HEAD")

        code, out, err = self.land(dry_run=True)

        self.assertEqual(code, 1)
        self.assertIn("not an ancestor", err)
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"), tip)
        self.assertEqual(self.execs, [])
        self.assertEqual(self.ran(), [])

    def row_files(self, repo, ids, what="z"):
        """One file per row under docs/plan/followups/ (F853)."""
        for row_id in ids:
            write(os.path.join(repo, "docs/plan/followups", row_id + ".tsv"),
                  "%s\t2026-11-08\tx\ty\t%s\topen\n" % (row_id, what))

    def split_on_main(self, ids):
        """main moves to one file per row, holding the rows `ids`; the lane
        rebases onto it."""
        git(self.main, "rm", "-q", "--ignore-unmatch",
            "docs/plan/followups.tsv")
        self.row_files(self.main, ids)
        git(self.main, "add", "-A")
        git(self.main, "commit", "-q", "-m", "1.3: split")
        git(self.lane, "fetch", "-q", "origin")
        git(self.lane, "rebase", "-q", "origin/main")

    def commit_lane(self, subject):
        git(self.lane, "add", "-A")
        git(self.lane, "commit", "-q", "-m", subject)
        self.review_both()

    def test_a_branch_that_moves_the_rows_into_files_lands(self):
        # F853: the split itself adds no row, so no number needs issuing.
        self.followup_rows(["F5", "F6"], [])
        git(self.lane, "rm", "-q", "docs/plan/followups.tsv")
        self.row_files(self.lane, ["F5", "F6"])
        self.commit_lane("1.4: split")

        code, _, err = self.land()

        self.assertEqual((code, err), (0, ""))

    def test_a_branch_that_drops_a_row_in_the_move_is_refused(self):
        self.followup_rows(["F5", "F6"], [])
        git(self.lane, "rm", "-q", "docs/plan/followups.tsv")
        self.row_files(self.lane, ["F5"])
        self.commit_lane("1.4: split, losing F6")

        code, _, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("deletes", err)
        self.assertIn("F6", err)
        self.assertEqual(self.ran(), [])

    def test_a_branch_that_deletes_a_row_file_is_refused(self):
        self.split_on_main(["F5", "F6"])
        git(self.lane, "rm", "-q", "docs/plan/followups/F6.tsv")
        self.commit_lane("1.4: drop F6")

        code, _, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("F6", err)
        self.assertEqual(self.ran(), [])

    def test_a_branch_with_the_single_file_after_the_split_is_refused(self):
        self.split_on_main(["F5"])
        write(os.path.join(self.lane, "docs/plan/followups.tsv"),
              self.HEADER + "F6\t2026-11-08\tx\ty\tz\topen\n")
        self.issue("F6")
        self.commit_lane("1.4: a row in the old file")

        code, _, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("one file per row", err)
        self.assertEqual(self.ran(), [])

    def test_a_new_row_file_must_have_an_issued_number(self):
        self.split_on_main(["F5"])
        self.row_files(self.lane, ["F6"], "new")
        self.commit_lane("1.4: a row")

        code, _, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("F6", err)
        self.assertIn("f-number allocate", err)

    def test_a_new_row_file_with_an_issued_number_lands(self):
        self.split_on_main(["F5"])
        self.row_files(self.lane, ["F6"], "new")
        self.issue("F6")
        self.commit_lane("1.4: a row")

        code, _, err = self.land()

        self.assertEqual((code, err), (0, ""))

    def test_a_missing_register_says_so(self):
        self.followup_rows(["F5"], ["F6"])

        code, _, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("f_numbers.issued", err)
        self.assertIn("register", err)
        self.assertNotIn("Traceback", err)

    def test_an_unreadable_register_is_a_refusal_not_a_traceback(self):
        self.followup_rows(["F5"], ["F6"])
        os.makedirs(os.path.join(self.dashboard, "f_numbers.issued"))

        code, _, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed:", err)
        self.assertIn("f_numbers.issued", err)
        self.assertNotIn("Traceback", err)

    def test_the_ancestor_log_holds_no_copy_of_the_ledger(self):
        self.followup_rows(["F5"], ["F6"])
        self.issue("F6")

        self.land()

        with open(os.path.join(self.lane, ".review", "land-ancestor.log"),
                  encoding="utf-8") as f:
            self.assertNotIn("2026-11-08", f.read())

    def test_a_changed_followups_row_needs_no_issued_number(self):
        self.followup_rows(["F5"], [], edited=["F5"])

        code, _, err = self.land()

        self.assertEqual((code, err), (0, ""))

    def test_reviewed_admission_is_durable_before_presubmit_starts(self):
        execute = land.run_step_command
        admissions = []

        def observe(cwd, log, mode, command):
            if "--config=presubmit" in command:
                with open(self.env.path(land.QUEUE_RECORD),
                          encoding="utf-8") as source:
                    record = json.load(source)
                admissions.append(record)
                self.assertEqual(record["current"]["members"],
                                 record["waiting"])
                self.assertEqual(record["waiting"][0]["tip"],
                                 git(self.lane, "rev-parse", "HEAD"))
                self.assertIn("Reviewed-By:", self.message())
            return execute(cwd, log, mode, command)

        with mock.patch.object(land, "run_step_command", side_effect=observe):
            code, out, err = self.land()
        self.assertEqual(code, 0, (out, err))
        self.assertEqual(len(admissions), 1)
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as source:
            self.assertEqual(json.load(source)["waiting"], [])

    def enqueue_other(self, number="4", branch="step-2", name="other-member",
                      text="x\n"):
        """A second author: real admission gates, with recorded review."""
        repo = os.path.join(self.env.lanes_root, "lane-" + number)
        git(self.home, "clone", "--quiet", self.main, repo)
        write(os.path.join(repo, ".git/info/exclude"), "/.review/\n")
        git(repo, "checkout", "--quiet", "-b", branch)
        commit(repo, "1.5: independent queued change", name=name, text=text)
        for role in ("dcfs-reviewer", STYLE):
            out, err = io.StringIO(), io.StringIO()
            code = review_verdict.main(
                ["record", "--repo", repo, "--commit",
                 git(repo, "rev-parse", "HEAD"), "--model", "claude-opus-5-5",
                 "--role", role, "--verdict", "MERGE", "--round", "1"],
                environ={"DCFS_DASHBOARD_DIR": self.dashboard},
                stdout=out, stderr=err)
            self.assertEqual(code, 0, err.getvalue())
        log = os.path.join(repo, ".review/admit.log")
        land.run_ancestor(1, land.ANCESTOR, repo, log, branch, self.env)
        land.run_review(2, land.REVIEW, repo, log, branch, self.dashboard,
                        io.StringIO())
        member = {"lane": number, "branch": branch,
                  "tip": git(repo, "rev-parse", "HEAD")}
        with land.queue_transaction(self.env, land.QUEUE_BATCH_SIZE) as state:
            state.enqueue(**member)
        # Like the primary fixture, each author has a main-only gate. The
        # fake repository's main intentionally does not track these tools.
        gate = land.gate_dir(repo)
        git(repo, "worktree", "add", "--quiet", "--detach", gate, "origin/main")
        for name in land.SELF_FILES + ("bazel_gate.py", "merge_lane.py"):
            path = os.path.join(self.gate, "tools/agents", name)
            with open(path, encoding="utf-8") as source:
                write(os.path.join(gate, "tools/agents", name), source.read())
        return repo, member

    def test_git_never_runs_under_the_dashboard_lock(self):
        self.enqueue_other()
        execute = land.run_git

        def observe(*args, **kwargs):
            with open(self.env.path("lock"), "a", encoding="utf-8") as handle:
                try:
                    fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
                except BlockingIOError:
                    self.fail("git ran under the shared dashboard lock")
            return execute(*args, **kwargs)

        with mock.patch.object(land, "run_git", observe):
            code, out, err = self.land()
        self.assertEqual((code, err), (0, ""), out)

    def test_two_queued_members_test_once_and_land_the_exact_linear_tree(self):
        other, first = self.enqueue_other()
        base = self.origin_main()
        tested, manifests = [], []
        submit, merge = land.run_presubmit, land.run_merge_lane

        def observe_test(number, name, repo, log):
            self.assertFalse(self.lock_is_taken())
            tested.append(git(repo, "rev-parse", "HEAD"))
            return submit(number, name, repo, log)

        def observe_merge(*args, **kwargs):
            self.assertTrue(self.lock_is_taken())
            with open(args[-1], encoding="utf-8") as source:
                manifests.append(json.load(source))
            return merge(*args, **kwargs)

        with mock.patch.object(land, "run_presubmit", observe_test):
            with mock.patch.object(land, "run_merge_lane", observe_merge):
                code, out, err = self.land(real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        self.assertEqual(len(tested), 1)
        self.assertEqual(self.origin_main(), tested[0])
        self.assertEqual(manifests[0], manifests[1])
        members = manifests[0]["members"]
        self.assertEqual([m["lane"] for m in members], ["4", "3"])
        self.assertEqual(members[0]["tip"], first["tip"])
        self.assertEqual(members[0]["parent"], base)
        self.assertEqual(members[1]["parent"], members[0]["integrated"])
        self.assertEqual(members[1]["integrated"], tested[0])
        self.assertEqual(git(other, "rev-parse", "HEAD"), first["tip"])
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"),
                         members[1]["tip"])
        for path in ("other-member", "tools/agents/bazel_gate.py"):
            git(self.main, "cat-file", "-e", "HEAD:" + path)

    def test_restart_after_fast_forward_consumes_prefix_without_retesting(self):
        self.enqueue_other()
        merge = land.run_merge_lane

        def crash_after_merge(*args, **kwargs):
            value = merge(*args, **kwargs)
            if not args[CHECK_ARG]:
                raise RuntimeError("runner died after fast-forward")
            return value

        with mock.patch.object(land, "run_merge_lane", crash_after_merge):
            with self.assertRaisesRegex(RuntimeError, "died after"):
                self.land(real_merge=True)
        landed = self.origin_main()
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as source:
            self.assertEqual(len(json.load(source)["waiting"]), 2)
        code, out, err = self.land(real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        self.assertEqual(self.origin_main(), landed)
        submissions = [c for c in self.calls_of("bazel_gate")
                       if c["argv"][1] == "test"]
        self.assertEqual(len(submissions), 1)
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as source:
            self.assertEqual(json.load(source)["waiting"], [])
        self.assertFalse(os.path.exists(
            self.env.path("merge_queue_landing.json")))

    def test_main_move_retests_one_combined_batch_not_each_waiting_branch(self):
        other, first = self.enqueue_other()
        base = self.origin_main()
        tested = []
        submit = land.run_presubmit

        def observe(number, name, repo, log):
            self.assertFalse(self.lock_is_taken())
            with open(self.env.path(land.QUEUE_RECORD),
                      encoding="utf-8") as source:
                run = json.load(source)["current"]
            tested.append((run, git(repo, "rev-parse", "HEAD")))
            return submit(number, name, repo, log)

        with mock.patch.object(land, "run_presubmit", observe):
            code, out, err = self.land(move=1, real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        self.assertEqual(len(tested), 2)
        self.assertEqual(tested[0][0]["members"], tested[1][0]["members"])
        self.assertEqual(len(tested[1][0]["members"]), 2)
        self.assertEqual(tested[0][0]["base"], base)
        self.assertNotEqual(tested[1][0]["base"], base)
        self.assertNotEqual(tested[0][1], tested[1][1])
        self.assertEqual(self.origin_main(), tested[1][1])
        self.assertEqual(git(other, "rev-parse", "HEAD"), first["tip"])
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"),
                         tested[1][0]["members"][1]["tip"])

    def test_invalidation_after_ff_does_not_repeat_already_landed_members(self):
        self.enqueue_other()
        merge = land.run_merge_lane
        changed = []

        def invalidate_after_merge(*args, **kwargs):
            value = merge(*args, **kwargs)
            if not args[CHECK_ARG]:
                with land.queue_transaction(
                        self.env, land.QUEUE_BATCH_SIZE) as state:
                    run = state.current
                    tip = commit(self.lane, "1.7: next author work",
                                 name="after-ff")
                    changed.append(tip)
                    state.invalidate(run["base"], {"3": tip})
            return value

        with mock.patch.object(land, "run_merge_lane", invalidate_after_merge):
            code, out, err = self.land(real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        self.assertEqual(len(changed), 1)
        self.assertIsNone(land.queue_outcome(self.env, {"tip": changed[0]}))
        absent = land.run_git(self.main, os.path.join(
            self.lane, ".review/after-ff.log"), "w", "cat-file", "-e",
            "HEAD:after-ff")
        self.assertNotEqual(absent.returncode, 0)
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as source:
            self.assertEqual(json.load(source)["waiting"], [])
        self.assertEqual(len([c for c in self.calls_of("bazel_gate")
                              if c["argv"][1] == "test"]), 1)

    def test_invalid_landing_journal_refuses_without_discarding_recovery(self):
        self.assertEqual(self.land(fail="merge")[0], 1)
        journal = self.env.path("merge_queue_landing.json")
        with open(journal, encoding="utf-8") as source:
            record = json.load(source)
        record["tip"] = "not-an-object-id"
        write(journal, json.dumps(record))
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as source:
            before = json.load(source)
        code, out, err = self.land()
        self.assertEqual(code, 1, out)
        self.assertIn("invalid landing journal", err)
        with open(journal, encoding="utf-8") as source:
            self.assertEqual(json.load(source), record)
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as source:
            self.assertEqual(json.load(source), before)

    def test_restart_before_fast_forward_retests_without_losing_members(self):
        self.enqueue_other()
        base = self.origin_main()
        merge = land.run_merge_lane

        def crash_before_merge(*args, **kwargs):
            if not args[CHECK_ARG]:
                raise RuntimeError("runner died before fast-forward")
            return merge(*args, **kwargs)

        with mock.patch.object(land, "run_merge_lane", crash_before_merge):
            with self.assertRaisesRegex(RuntimeError, "died before"):
                self.land(real_merge=True)
        self.assertEqual(self.origin_main(), base)
        code, out, err = self.land(real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        self.assertNotEqual(self.origin_main(), base)
        submissions = [c for c in self.calls_of("bazel_gate")
                       if c["argv"][1] == "test"]
        self.assertEqual(len(submissions), 2)
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as source:
            self.assertEqual(json.load(source)["waiting"], [])

    def test_conflicting_member_returns_to_author_and_tail_still_lands(self):
        _, good = self.enqueue_other(name="shared")
        _, bad = self.enqueue_other("5", "step-3", "shared", "conflict\n")
        code, out, err = self.land(real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        self.assertTrue(land.queue_outcome(self.env, good)["ok"])
        refusal = land.queue_outcome(self.env, bad)
        self.assertFalse(refusal["ok"])
        self.assertIn("step-3", refusal["why"])
        self.assertIn("batch rebase conflicted", refusal["why"])
        git(self.main, "cat-file", "-e", "HEAD:tools/agents/bazel_gate.py")
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as src:
            self.assertEqual(json.load(src)["waiting"], [])

    def drain_stat(self):
        stat = os.stat(self.env.path(land.QUEUE_RECORD))
        return stat.st_ino, stat.st_mtime_ns

    def test_batches_drained_from_different_lanes_share_one_standalone_clone(
            self):
        # lane-200, F1080: lane-200 is a standalone clone of main with its own
        # .gate, not a worktree of whichever lane drained first. Lanes 4 and 6
        # drain: main tracks lane 3's fake gate tools once lane 3 lands, so lane
        # 3 stays out of the queue.
        self.enqueue_other("4", "step-2", "m4")
        self.enqueue_other("5", "step-3", "m5")
        code, out, err = self.land(lane="4", branch="step-2",
                                   real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        workspace = os.path.join(self.env.lanes_root, land.QUEUE_TREE)
        common = git(workspace, "rev-parse", "--path-format=absolute",
                     "--git-common-dir")
        self.assertEqual(os.path.realpath(common),
                         os.path.realpath(os.path.join(workspace, ".git")))
        self.enqueue_other("6", "step-4", "m6")
        self.enqueue_other("7", "step-5", "m7")
        code, out, err = self.land(lane="6", branch="step-4",
                                   real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        for path in ("m4", "m5", "m6", "m7"):
            git(self.main, "cat-file", "-e", "HEAD:" + path)
        for number in ("3", "4", "6"):
            lane_dir = os.path.join(self.env.lanes_root, "lane-" + number)
            self.assertNotIn(land.QUEUE_TREE,
                             git(lane_dir, "worktree", "list"))

    def test_a_main_that_moves_before_construction_blames_no_member(self):
        # formal/merge_queue.tla Invalidate: the follow-up rows and review
        # findings of a member are judged against the batch's `parent`, not
        # against the origin/main that the persistent clone fetched after the
        # base was read.
        _, first = self.enqueue_other("4", "step-2", "m4")
        _, second = self.enqueue_other("5", "step-3", "m5")
        execute = land.run_git
        moved = []

        def move_main(repo, log, mode, *args, **kwargs):
            if (repo.endswith(land.QUEUE_TREE) and not moved
                    and args == ("fetch", "--quiet", "origin")):
                moved.append(commit(
                    self.main, "1.9: main takes a row",
                    name="docs/plan/followups.tsv",
                    text=self.HEADER + "F9\t2026-11-08\tx\ty\tz\topen\n"))
            return execute(repo, log, mode, *args, **kwargs)

        with mock.patch.object(land, "run_git", move_main):
            code, out, err = self.land(real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        self.assertEqual(len(moved), 1)
        for member in (first, second):
            self.assertTrue(land.queue_outcome(self.env, member)["ok"],
                            land.queue_outcome(self.env, member))

    def test_an_ejected_commit_with_an_expired_receipt_is_not_reported_queued(
            self):
        self.enqueue_other()
        self.enqueue_other("5", "step-3", "bad-member")
        self.assertEqual(
            self.land(real_merge=True, bad_path="bad-member")[0], 0)
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as src:
            bad = json.load(src)["ejected"][0]
        os.unlink(land.queue_outcome_path(self.env, bad))
        code, out, err = self.land(lane="5", branch="step-3")
        self.assertEqual(code, 1, out)
        self.assertIn("step-3 was already ejected by //pkg:broken", err)
        self.assertNotIn("queued; not landed", err)

    def test_a_stale_failure_receipt_of_a_commit_not_ejected_does_not_block_it(
            self):
        self.assertEqual(self.land(fail="presubmit")[0], 1)
        tip = git(self.lane, "rev-parse", "HEAD")
        member = {"lane": "3", "branch": "step-1", "tip": tip}
        with land.queue_transaction(self.env, land.QUEUE_BATCH_SIZE) as state:
            state.restart()
            state.forget(list(state.waiting))
        land.queue_outcome(self.env, member, {
            "ok": False, "why": "an old refusal", "target": "//pkg:old",
            "refused": False, "number": 3, "name": land.PRESUBMIT})
        code, out, err = self.land(real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        self.assertTrue(land.queue_outcome(self.env, member)["ok"])

    def test_the_queue_file_is_untouched_until_main_s_land_runs(self):
        # docs/rules/process/fleet-services-run-from-main.md: the resume block
        # read and rewrote merge_queue.json with whatever land.py this process
        # started on, before the hand-over.
        self.assertEqual(self.land(fail="presubmit")[0], 1)
        before = self.drain_stat()
        seen = []
        reexec = self.reexec

        def exec_(*argv):
            seen.append(self.drain_stat())
            return reexec(*argv)

        stale = {name: b"an older main's" for name in land.SELF_FILES}
        with mock.patch.object(land, "STARTED_WITH", stale):
            with mock.patch.object(self, "reexec", exec_):
                self.land()
        self.assertEqual(seen, [before])

    def test_a_land_that_main_changed_during_review_hands_over_before_testing(
            self):
        # docs/rules/process/fleet-services-run-from-main.md: SELF_FILES moved
        # on main during step 2 (or while waiting on the runner lock); the drain
        # checks after every queue_base.
        review = land.run_review

        def change_main(*args, **kwargs):
            review(*args, **kwargs)
            commit(self.main, "1.9: main changes land", name="tools/agents/"
                   "land.py", text="# a newer land\n")

        with mock.patch.object(land, "run_review", change_main):
            code, out, err = self.land()
        self.assertEqual(len(self.execs), 1, (out, err))
        self.assertEqual(self.ran(), [])
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as src:
            record = json.load(src)
        self.assertIsNone(record["current"])
        self.assertEqual(len(record["waiting"]), 1)

    def test_a_renamed_branch_at_the_same_tip_is_readmitted(self):
        # formal/merge_queue.tla Enqueue: the old admission names the old
        # branch; the same tip under a new name raised "queued member changed:
        # invalidate first".
        self.assertEqual(self.land(fail="presubmit")[0], 1)
        git(self.lane, "branch", "-m", "step-1", "renamed")
        code, out, err = self.land(branch="renamed", real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as src:
            self.assertEqual(json.load(src)["waiting"], [])

    def test_a_stale_entry_of_another_moved_lane_does_not_block_admission(
            self):
        # formal/merge_queue.tla Enqueue: lane 4 moved on after admission; its
        # stale entry holds the branch name the lane 3 branch now takes
        # ("duplicate queued branch or tip").
        other, stale = self.enqueue_other("4", "step-2", "m4")
        commit(other, "1.6: lane 4 moved on", name="m4b")
        git(self.lane, "branch", "-m", "step-1", "step-2")
        code, out, err = self.land(branch="step-2", real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        self.assertFalse(land.queue_outcome(self.env, stale)["ok"])

    def test_a_member_already_on_main_is_consumed_not_tested(self):
        # formal/merge_queue.tla Invalidate: a tip that landed outside the queue
        # stays queued, and merge_lane then refuses "nothing to merge" on every
        # run.
        other, member = self.enqueue_other("4", "step-2", "m4")
        git(self.main, "fetch", "--quiet", other, "refs/heads/step-2")
        git(self.main, "merge", "--quiet", "--ff-only", "FETCH_HEAD")
        manifests = []
        merge = land.run_merge_lane

        def observe(*args, **kwargs):
            with open(args[-1], encoding="utf-8") as source:
                manifests.append(json.load(source))
            return merge(*args, **kwargs)

        with mock.patch.object(land, "run_merge_lane", observe):
            code, out, err = self.land(real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        self.assertTrue(land.queue_outcome(self.env, member)["ok"])
        for manifest in manifests:
            self.assertEqual([m["lane"] for m in manifest["members"]], ["3"])

    def test_a_check_refusal_of_a_batch_splits_and_ejects_its_culprit(self):
        # formal/merge_queue.tla Reject: a deterministic merge_lane --check
        # refusal of the tree (commit subjects, repo shape) is a gate defect:
        # Reject, not a halt.
        other, bad = self.enqueue_other("4", "step-2", "m4")
        code, out, err = self.land(real_merge=True, refuse_lane="4")
        self.assertEqual((code, err), (0, ""), out)
        refusal = land.queue_outcome(self.env, bad)
        self.assertFalse(refusal["ok"])
        self.assertIn("step-2", refusal["why"])
        self.assertIn(land.MERGE_LANE_TARGET, refusal["why"])
        self.assertIn("commit subjects refuse lane-4", refusal["why"])
        self.assertIn("land-queue-failure.log", refusal["why"])
        self.assertEqual((refusal["number"], refusal["name"]),
                         (4, land.CHECK))
        self.assertEqual(refusal["target"], land.MERGE_LANE_TARGET)
        git(self.main, "cat-file", "-e", "HEAD:tools/agents/bazel_gate.py")
        absent = land.run_git(self.main, os.path.join(
            self.lane, ".review/absent.log"), "w", "cat-file", "-e",
            "HEAD:m4")
        self.assertNotEqual(absent.returncode, 0)
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as src:
            record = json.load(src)
        self.assertEqual(record["waiting"], [])
        self.assertEqual([m["tip"] for m in record["ejected"]], [bad["tip"]])

    def test_a_check_with_no_answer_never_ejects_a_member(self):
        # docs/rules/process/fail-no-answer.md: merge_lane --check status 3
        # is a host or input that could not answer, not a gate defect.
        other, bad = self.enqueue_other("4", "step-2", "m4")
        with mock.patch.dict(os.environ, {"LAND_FAKE_CHECK_STATUS": "3"}):
            code, out, err = self.land(real_merge=True, refuse_lane="4")
        self.assertEqual(code, 1, out)
        self.assertIn("step 4 (check) failed: exited with status 3", err)
        self.assertIsNone(land.queue_outcome(self.env, bad))
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as src:
            record = json.load(src)
        self.assertEqual(record["ejected"], [])
        self.assertIn(bad["tip"], [m["tip"] for m in record["waiting"]])

    def test_member_drift_in_a_check_invalidates_never_rejects(self):
        # formal/merge_queue.tla Invalidate: merge_lane --check status 4
        # says a queued member's checkout moved after the batch was built.
        other, moved = self.enqueue_other("4", "step-2", "m4")
        with mock.patch.dict(os.environ, {"LAND_FAKE_CHECK_STATUS": "4"}):
            code, out, err = self.land(real_merge=True, refuse_lane="4")
        self.assertEqual((code, err), (0, ""), out)
        outcome = land.queue_outcome(self.env, moved)
        self.assertFalse(outcome["ok"])
        self.assertIn("queued member changed", outcome["why"])
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as src:
            record = json.load(src)
        self.assertEqual((record["ejected"], record["waiting"]), ([], []))
        git(self.main, "cat-file", "-e", "HEAD:tools/agents/bazel_gate.py")

    def test_a_refused_member_behind_a_clean_prefix_lets_it_land_first(self):
        # formal/merge_queue.tla Split: members[:i] land before the rest,
        # which never ride in the presubmit of the prefix.
        _, good = self.enqueue_other(name="shared")
        _, bad = self.enqueue_other("5", "step-3", "shared", "conflict\n")
        _, late = self.enqueue_other("6", "step-4", "late-member")
        code, out, err = self.land(real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        self.assertTrue(land.queue_outcome(self.env, good)["ok"])
        self.assertTrue(land.queue_outcome(self.env, late)["ok"])
        # Receipts are bounded to one batch, so the evicted member's has
        # expired behind the three newer ones; its author was told.
        self.assertIn("returned to author: batch rebase conflicted: step-3",
                      out)
        submissions = [c for c in self.calls_of("bazel_gate")
                       if c["argv"][1] == "test"]
        self.assertEqual(len(submissions), 2)

    def test_a_refused_first_member_is_evicted_and_the_rest_land(self):
        # formal/merge_queue.tla Invalidate at index 0: nothing precedes it.
        _, first = self.enqueue_other()
        integrate = land.integrate_queue_member

        def refuse_first(env, workspace, member, base, parent, log):
            if member == first:
                raise land.MemberRefused(member, "first refused", log)
            return integrate(env, workspace, member, base, parent, log)

        with mock.patch.object(land, "integrate_queue_member", refuse_first):
            code, out, err = self.land(real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        outcome = land.queue_outcome(self.env, first)
        self.assertFalse(outcome["ok"])
        self.assertIn("first refused", outcome["why"])
        submissions = [c for c in self.calls_of("bazel_gate")
                       if c["argv"][1] == "test"]
        self.assertEqual(len(submissions), 1)

    def test_an_interrupted_bazel_status_never_ejects_a_singleton(self):
        # docs/rules/process/fail-no-answer.md: only statuses 1 and 3 blame a
        # target; 8 and 143 are the run's.
        for status in (8, 143):
            with self.subTest(status=status):
                code, out, err = self.land(bad_path="tools/agents/bazel_gate"
                                           ".py", bad_status=status)
                self.assertEqual(code, 1, out)
                self.assertIn("step 3 (presubmit) failed: exited with status "
                              "%d" % status, err)
                with open(self.env.path(land.QUEUE_RECORD),
                          encoding="utf-8") as src:
                    record = json.load(src)
                self.assertEqual(len(record["waiting"]), 1)
                self.assertEqual(record["ejected"], [])

    def test_recovery_after_fast_forward_prints_merged_without_history_walk(
            self):
        # docs/rules/process/reuse-existing-paths.md: a resumed land prints its
        # `merged ...` line, and finds the landed tip with cat-file and merge-
        # base, not `git rev-list`.
        merge = land.run_merge_lane

        def crash_after_merge(*args, **kwargs):
            value = merge(*args, **kwargs)
            if not args[CHECK_ARG]:
                raise RuntimeError("runner died after fast-forward")
            return value

        with mock.patch.object(land, "run_merge_lane", crash_after_merge):
            with self.assertRaisesRegex(RuntimeError, "died after"):
                self.land(real_merge=True)
        code, out, err = self.land(real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        self.assertIn("merged ", out)
        with open(os.path.join(self.lane, ".review/land-presubmit.log"),
                  encoding="utf-8") as source:
            self.assertNotIn("rev-list", source.read())

    def test_rebase_index_lock_is_infrastructure_not_an_author_refusal(self):
        _, member = self.enqueue_other()
        execute = land.run_git
        statuses = []

        def lock_rebase(repo, log, mode, *args, **kwargs):
            if (args[:2] != ("rebase", "--quiet")
                    or args[3] == args[4]):
                return execute(repo, log, mode, *args, **kwargs)
            lock = git(repo, "rev-parse", "--path-format=absolute",
                       "--git-path", "index.lock")
            with open(lock, "x", encoding="utf-8"):
                try:
                    result = execute(repo, log, mode, *args, **kwargs)
                    statuses.append(result.returncode)
                    return result
                finally:
                    os.unlink(lock)

        with mock.patch.object(land, "run_git", lock_rebase):
            code, out, err = self.land(real_merge=True)
        self.assertEqual(code, 1, out)
        self.assertIn("index.lock", err)
        self.assertNotIn("batch rebase conflicted", err)
        self.assertEqual(statuses, [1])
        self.assertIsNone(land.queue_outcome(self.env, member))
        with land.queue_transaction(self.env, land.QUEUE_BATCH_SIZE) as state:
            self.assertIn(member, state.waiting)
            self.assertEqual(len(state.waiting), 2)

    def test_construction_refusal_does_not_evict_a_replacement_admission(self):
        self.enqueue_other(name="shared")
        repo, refused = self.enqueue_other("5", "step-3", "shared",
                                            "conflict\n")
        integrate = land.integrate_queue_member
        replacement = []

        def replace_after_conflict(env, workspace, member, base, parent, log):
            try:
                return integrate(env, workspace, member, base, parent, log)
            except land.MemberRefused:
                self.assertEqual(member, refused)
                self.assertEqual(replacement, [])
                git(repo, "rm", "--quiet", "shared")
                write(os.path.join(repo, "fixed-member"), "fixed\n")
                git(repo, "add", "fixed-member")
                git(repo, "commit", "--amend", "--quiet", "--no-edit")
                for role in ("dcfs-reviewer", STYLE):
                    error = io.StringIO()
                    code = review_verdict.main(
                        ["record", "--repo", repo, "--commit",
                         git(repo, "rev-parse", "HEAD"),
                         "--model", "claude-opus-5-5", "--role", role,
                         "--verdict", "MERGE", "--round", "1"],
                        environ={"DCFS_DASHBOARD_DIR": self.dashboard},
                        stdout=io.StringIO(), stderr=error)
                    self.assertEqual(code, 0, error.getvalue())
                land.run_review(2, land.REVIEW, repo, log, "step-3",
                                self.dashboard, io.StringIO())
                fresh = dict(refused, tip=git(repo, "rev-parse", "HEAD"))
                land.enqueue_reviewed_member(env, fresh, base, log)
                replacement.append(fresh)
                raise

        with mock.patch.object(land, "integrate_queue_member",
                               replace_after_conflict):
            code, out, err = self.land(real_merge=True)
        self.assertEqual((code, err), (0, ""), out)
        self.assertEqual(len(replacement), 1)
        self.assertTrue(land.queue_outcome(self.env, replacement[0])["ok"])
        self.assertNotEqual(replacement[0]["tip"], refused["tip"])
        git(self.main, "cat-file", "-e", "HEAD:fixed-member")

    def test_failing_batch_bisects_and_returns_only_bad_member_with_target(
            self):
        good_repo, good = self.enqueue_other()
        bad_repo, bad = self.enqueue_other("5", "step-3", "bad-member")
        code, out, err = self.land(real_merge=True, bad_path="bad-member")
        self.assertEqual((code, err), (0, ""), out)
        git(self.main, "cat-file", "-e", "HEAD:other-member")
        absent = land.run_git(self.main, os.path.join(
            self.lane, ".review/absent.log"), "w", "cat-file", "-e",
            "HEAD:bad-member")
        self.assertNotEqual(absent.returncode, 0)
        git(self.main, "cat-file", "-e", "HEAD:tools/agents/bazel_gate.py")
        self.assertTrue(land.queue_outcome(self.env, good)["ok"])
        outcome = land.queue_outcome(self.env, bad)
        self.assertFalse(outcome["ok"])
        self.assertIn("//pkg:broken", outcome["why"])
        self.assertIn("step-3", outcome["why"])
        self.assertIn("//pkg:broken", out)
        self.assertEqual(git(good_repo, "rev-parse", "HEAD"), good["tip"])
        self.assertEqual(git(bad_repo, "rev-parse", "HEAD"), bad["tip"])
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as source:
            record = json.load(source)
        self.assertEqual(record["waiting"], [])
        self.assertEqual([m["tip"] for m in record["ejected"]], [bad["tip"]])
        self.assertEqual(record["ejected"][0]["target"], "//pkg:broken")
        with open(os.path.join(bad_repo, ".review/land-queue-failure.log"),
                  encoding="utf-8") as source:
            self.assertIn("//pkg:broken FAILED", source.read())

    def test_cleaned_member_can_readmit_the_same_reviewed_commit(self):
        other, member = self.enqueue_other()
        path = os.path.join(other, "other-member")
        with open(path, encoding="utf-8") as source:
            original = source.read()
        write(path, "temporarily dirty\n")
        code, out, err = self.land()
        self.assertEqual((code, err), (0, ""), out)
        write(path, original)
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(land, "__file__", os.path.join(
                land.gate_dir(other), "tools/agents/land.py")):
            code = land.land(self.env, "4", "step-2", out, err,
                             reexec=self.reexec)
        self.assertEqual((code, err.getvalue()), (0, ""), out.getvalue())
        self.assertTrue(land.queue_outcome(self.env, member)["ok"])

    def test_a_dirty_queued_member_is_evicted_and_clean_ones_still_land(self):
        other, member = self.enqueue_other()
        write(os.path.join(other, "other-member"), "edited after review\n")

        code, out, err = self.land()

        self.assertEqual((code, err), (0, ""), out)
        outcome = land.queue_outcome(self.env, member)
        self.assertFalse(outcome["ok"])
        self.assertIn("the tree is not clean", outcome["why"])
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as src:
            self.assertEqual(json.load(src)["waiting"], [])

    def test_a_detached_or_deleted_queued_branch_is_evicted_not_wedged(self):
        other, member = self.enqueue_other()
        git(other, "checkout", "--quiet", "--detach")

        code, out, err = self.land()

        self.assertEqual((code, err), (0, ""), out)
        self.assertIn("branch changed", land.queue_outcome(
            self.env, member)["why"])

    def test_the_batch_tree_is_persistent_and_leaves_no_temporary_tree(self):
        self.enqueue_other()
        self.assertEqual(land.QUEUE_TREE, "lane-200")

        code, out, err = self.land(real_merge=True)

        self.assertEqual((code, err), (0, ""), out)
        self.assertTrue(os.path.isdir(os.path.join(
            self.env.lanes_root, land.QUEUE_TREE)))
        leftovers = [name for name in os.listdir(
            os.path.join(self.lane, land.LOG_DIR))
            if name.startswith("merge-queue-")]
        self.assertEqual(leftovers, [])

    def test_a_landed_member_receipt_carries_the_merged_line(self):
        _, member = self.enqueue_other()

        code, out, err = self.land(real_merge=True)

        self.assertEqual((code, err), (0, ""), out)
        self.assertTrue(land.queue_outcome(self.env, member)[
            "merged"].startswith("merged "))
        self.assertIn("merged ", out)

    def test_a_landed_caller_succeeds_when_a_later_batch_fails(self):
        member = {"lane": "3", "branch": "step-1", "tip": "a" * 40}

        def lands_then_fails(*args):
            land.queue_outcome(self.env, member, {"ok": True})
            raise land.StepFailed(3, land.PRESUBMIT, "later batch failed")

        with mock.patch.object(land, "drain_queue", lands_then_fails):
            land.drain_for(self.env, member, self.lane, io.StringIO(), None)
        other = dict(member, tip="b" * 40)
        with mock.patch.object(land, "drain_queue", lands_then_fails):
            with self.assertRaises(land.StepFailed):
                land.drain_for(self.env, other, self.lane, io.StringIO(),
                               None)

    def test_failure_receipt_creates_the_author_review_directory(self):
        other, member = self.enqueue_other()
        shutil.rmtree(os.path.join(other, ".review"))
        log = os.path.join(self.lane, ".review/failed-batch.log")
        write(log, "//pkg:broken FAILED\n")
        land.return_failed_member(self.env, member, "//pkg:broken", log,
                                  io.StringIO())
        receipt = land.queue_outcome(self.env, member)
        with open(receipt["log"], encoding="utf-8") as source:
            self.assertEqual(source.read(), "//pkg:broken FAILED\n")

    def test_unavailable_author_log_keeps_dashboard_evidence_and_receipt(self):
        other, member = self.enqueue_other()
        shutil.rmtree(os.path.join(other, ".review"))
        write(os.path.join(other, ".review"), "not a directory\n")
        log = os.path.join(self.lane, ".review/failed-batch.log")
        write(log, "//pkg:broken FAILED\n")
        out = io.StringIO()
        land.return_failed_member(self.env, member, "//pkg:broken", log, out)
        receipt = land.queue_outcome(self.env, member)
        self.assertFalse(receipt["ok"])
        self.assertEqual(receipt["target"], "//pkg:broken")
        self.assertTrue(receipt["log"].startswith(self.dashboard + os.sep))
        with open(receipt["log"], encoding="utf-8") as source:
            self.assertEqual(source.read(), "//pkg:broken FAILED\n")
        self.assertIn("author log unavailable", out.getvalue())

    def test_singleton_failure_returns_its_named_target_to_the_caller(self):
        code, out, err = self.land(bad_path="tools/agents/bazel_gate.py")
        self.assertEqual(code, 1)
        self.assertIn("step-1", err)
        self.assertIn("//pkg:broken", err)
        self.assertNotIn("merged ", out)

    def test_targetless_test_failure_splits_before_stopping_at_singleton(self):
        _, good = self.enqueue_other()
        with mock.patch.dict(os.environ, {"LAND_FAKE_NO_TARGET": "1"}):
            code, out, err = self.land(
                real_merge=True, bad_path="tools/agents/bazel_gate.py")
        self.assertEqual(code, 1, out)
        self.assertIn("exited with status 3", err)
        self.assertTrue(land.queue_outcome(self.env, good)["ok"])
        git(self.main, "cat-file", "-e", "HEAD:other-member")
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as src:
            record = json.load(src)
        self.assertEqual([m["lane"] for m in record["waiting"]], ["3"])
        self.assertEqual(record["ejected"], [])

    def test_infrastructure_failure_does_not_split_or_eject(self):
        self.enqueue_other()
        code, out, err = self.land(fail="presubmit")
        self.assertEqual(code, 1)
        self.assertIn("exited with status 1", err)
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as source:
            record = json.load(source)
        self.assertEqual(len(record["waiting"]), 2)
        self.assertEqual(record["ejected"], [])
        self.assertEqual(record["limit"], record["batch_size"])
        self.assertEqual(len(self.ran()), 1)

    def test_new_reviewed_tip_invalidates_its_stale_admission(self):
        self.assertEqual(self.land(fail="presubmit")[0], 1)
        old = git(self.lane, "rev-parse", "HEAD")
        commit(self.lane, "1.6: author fixes queued change", name="fixed")
        self.review_both()
        code, out, err = self.land()
        self.assertEqual((code, err), (0, ""), out)
        tip = git(self.lane, "rev-parse", "HEAD")
        self.assertNotEqual(tip, old)
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as source:
            self.assertEqual(json.load(source)["waiting"], [])
        self.assertTrue(land.queue_outcome(self.env, {"tip": tip})["ok"])

    def test_integrated_earlier_trailers_still_need_their_tree_records(self):
        log = os.path.join(self.lane, ".review/earlier-review.log")
        os.makedirs(os.path.dirname(log), exist_ok=True)
        land.run_review(2, land.REVIEW, self.lane, log, "step-1",
                        self.dashboard, io.StringIO())
        commit(self.lane, "1.8: later reviewed change", name="later-owned")
        self.review_both()
        self.enqueue_other()
        code, out, err = self.land()
        self.assertEqual(code, 1, out)
        self.assertIn("no recorded verdict of its tree gives", err)
        self.assertIn("only land writes Reviewed-By trailers", err)
        submissions = [c for c in self.calls_of("bazel_gate")
                       if c["argv"][1] == "test"]
        self.assertEqual([c["cwd"] for c in submissions],
                         [os.path.join(self.env.lanes_root, "lane-4")])
        receipt = land.queue_outcome(self.env, {
            "tip": git(self.lane, "rev-parse", "HEAD")})
        self.assertFalse(receipt["ok"])
        self.assertIn("no recorded verdict of its tree gives", receipt["why"])

    def test_success_runs_the_steps_in_order(self):
        code, out, err = self.land()

        self.assertEqual(code, 0)
        self.assertEqual(err, "")
        self.assertEqual([call["argv"] for call in self.ran()],
                         [self.PRESUBMIT, self.CHECK, self.MERGE])
        # The presubmit and every build run in the lane; merge_lane runs in
        # the gate checkout, as plain Python in isolated mode.
        self.assertEqual([call["cwd"] for call in self.ran()],
                         [self.lane, self.gate, self.gate])
        self.assertEqual([call["isolated"] for call in self.calls_of()],
                         [1] * len(self.calls_of()))
        # Bazel never runs in the gate checkout, and nothing of the lane's
        # own tools runs (its merge_lane.py exits loudly).
        for call in self.calls_of("bazel_gate"):
            self.assertEqual(call["cwd"], self.lane)
            self.assertNotEqual(call["argv"][1], "run")
        builds = [c for c in self.calls_of("bazel_gate")
                  if c["argv"][1] == "build"]
        self.assertEqual([c["argv"] for c in builds],
                         [self.BUILD, self.BUILD])
        # Each command's line names the gate checkout's copy of the tool.
        for name, tool in (("presubmit", "bazel_gate"), ("check", "merge_lane"),
                           ("merge", "merge_lane")):
            with open(os.path.join(
                    self.lane, ".review", "land-%s.log" % name),
                      encoding="utf-8") as f:
                self.assertIn("$ python3 -I %s/tools/agents/%s.py"
                              % (self.gate, tool), f.read())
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

    def test_a_branch_behind_origin_main_is_rebased_at_step_1(self):
        # Message 588 (Main): a land that waited behind another found main
        # moved, was refused at step 1 and cost a gate run and a message
        # each time. A pure rebase is the regate, inside the same land.
        commit(self.main, "1.4: main work", name="other")
        old_tip = git(self.lane, "rev-parse", "HEAD")

        code, out, err = self.land()

        self.assertEqual((code, err), (0, ""))
        self.assertIn("land: regate: main moved", out)
        self.assertNotEqual(git(self.lane, "rev-parse", "HEAD"), old_tip)
        self.assertEqual(git(self.lane, "rev-parse", "step-1~1"),
                         self.origin_main())
        # One pass of the gated steps, on the rebased tip.
        self.assertEqual([call["argv"] for call in self.ran()],
                         [self.PRESUBMIT, self.CHECK, self.MERGE])
        self.assertIn("land: step 1 (ancestor) done in ", out)

    def test_a_conflicting_move_is_refused_at_step_1_and_changes_nothing(
            self):
        base = git(self.lane, "rev-parse", "HEAD~1")
        tip = git(self.lane, "rev-parse", "HEAD")
        commit(self.main, "1.4: main work", name=".gitignore")

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed:", err)
        self.assertIn("regate: rebase onto origin/main conflicted", err)
        self.assertEqual(self.ran(), [])
        self.assert_not_rebased(base, tip)

    def test_a_move_whose_verdicts_cannot_be_carried_is_refused_at_step_1(
            self):
        base = git(self.lane, "rev-parse", "HEAD~1")
        tip = git(self.lane, "rev-parse", "HEAD")
        commit(self.main, "1.4: main work", name="other")
        error = review_verdict.RecordError("the patch differs")

        with mock.patch.object(review_verdict, "rebased_entries",
                               side_effect=error):
            code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed: regate: the verdicts "
                      "cannot be carried: the patch differs", err)
        self.assertEqual(self.ran(), [])
        self.assert_not_rebased(base, tip)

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
        self.assertIn("land: step 4 (check) failed: step-1 refused by "
                      "//tools/agents:merge_lane (exited with status 1)", err)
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

    def test_a_branchs_own_land_is_never_run_when_main_has_one(self):
        # land.py and the review_verdict.py it imports judge the branch (the
        # Reviewed-By trailers, which merge_lane never re-checks), so a branch
        # that edits them must be landed by main's copy: the entry point is
        # the gate checkout's, and a copy started from the lane hands over to
        # it right after step 1's fetch (F474, Main's ruling (a)); step 2
        # never runs in the branch's.
        with mock.patch.object(land, "__file__", os.path.join(
                self.lane, "tools/agents/land.py")):
            code, out, err = self.land()

        main_land = os.path.join(self.gate, "tools/agents/land.py")
        self.assertEqual(self.execs, [(
            "python3", ["python3", "-I", main_land, "--lane", "3", "--branch",
                        "step-1"])])
        self.assertEqual(code, 0, err)
        self.assertNotIn("step 2", out)
        self.assertEqual(self.calls_of(), [])

    def test_main_s_own_land_is_not_handed_over_again(self):
        # The copy in the gate checkout runs the steps itself: no loop.
        code, out, err = self.land()

        self.assertEqual(self.execs, [])
        self.assertEqual(code, 0, err)
        self.assertIn("land: step 5", out)

    def test_a_gate_copy_that_the_move_changed_starts_again(self):
        # The gate checkout moves to origin/main after the process started,
        # so the land.py or review_verdict.py it holds now may not be the
        # ones running: start again from them, once (the copy that comes up
        # finds them unchanged).
        stale = {name: b"an older main's" for name in land.SELF_FILES}
        with mock.patch.object(land, "STARTED_WITH", stale):
            code, out, err = self.land()

        main_land = os.path.join(self.gate, "tools/agents/land.py")
        self.assertEqual(self.execs, [(
            "python3", ["python3", "-I", main_land, "--lane", "3", "--branch",
                        "step-1"])])
        self.assertNotIn("step 2", out)

    def test_a_module_land_loaded_that_the_move_changed_starts_again(self):
        # Every module of main's tools that land loaded counts, not only
        # land.py and review_verdict.py: step 2 reads its verdicts' directory
        # from dashboard_lanes and premerge.
        tools = os.path.join(self.gate, "tools/agents")
        for name in ("dashboard_lanes.py", "premerge.py"):
            with self.subTest(name=name):
                started = land.read_sources(tools)
                write(os.path.join(tools, name), "# changed by the move\n")
                self.addCleanup(write, os.path.join(tools, name),
                                started_text(started, name))
                with mock.patch.object(land, "STARTED_WITH", started):
                    code, out, err = self.land()

                self.assertEqual(len(self.execs), 1, out + err)
                self.assertNotIn("step 2", out)

    def test_a_gate_without_a_land_is_refused_at_step_1(self):
        os.remove(os.path.join(self.gate, "tools/agents/land.py"))

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed: ", err)
        self.assertIn("land.py", err)
        self.assertNotIn("step 2", out)
        self.assertEqual(self.calls_of(), [])

    def test_the_lane_is_on_its_branch_at_its_tip_at_every_call(self):
        # The gate checkout is a worktree of its own: land runs the tools
        # there (refreshing it with git only) and never changes the working
        # lane's branch, whose warm Bazel output base a `git switch` would
        # invalidate. Every fake records the lane's HEAD and branch when it
        # runs. The first land rewrites the tip's message (step 2) before any
        # call; the second moves nothing.
        self.assertEqual(self.land()[0], 0)
        tip = git(self.lane, "rev-parse", "HEAD")
        self.assertGreaterEqual(len(self.calls_of()), 9)
        for call in self.calls_of():
            self.assertEqual((call["head"], call["branch"]), (tip, "step-1"))
        write(self.calls, "")

        code, out, err = self.land()

        self.assertEqual(code, 0, err)
        # NoRepeat: a completed admission is acknowledged without retesting.
        self.assertEqual(self.calls_of(), [])
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"), tip)
        self.assertEqual(git(self.lane, "symbolic-ref", "--short", "HEAD"),
                         "step-1")

    def test_land_never_detaches_the_lane(self):
        code, out, err = self.land()

        self.assertEqual(code, 0, err)
        # The lane stays checked out on its step branch; only the gate
        # checkout is detached, at origin/main.
        self.assertEqual(
            git(self.lane, "symbolic-ref", "--short", "HEAD"), "step-1")
        self.assertEqual(git(self.gate, "rev-parse", "HEAD"),
                         git(self.lane, "rev-parse", "origin/main"))

    def test_a_stale_gate_checkout_is_moved_to_origin_main(self):
        # A fixture that starts the gate at origin/main proves nothing: start
        # it on a commit of origin/main's tree that is not origin/main.
        main = git(self.lane, "rev-parse", "origin/main")
        stale = git(self.lane, "commit-tree", main + "^{tree}", "-p", main,
                    "-m", "stale")
        git(self.gate, "checkout", "-q", "--detach", stale)
        self.assertNotEqual(git(self.gate, "rev-parse", "HEAD"),
                            git(self.lane, "rev-parse", "origin/main"))

        code, out, err = self.land()

        self.assertEqual(code, 0, err)
        self.assertEqual(git(self.gate, "rev-parse", "HEAD"),
                         git(self.lane, "rev-parse", "origin/main"))
        # Detached, as the foreman makes it.
        self.assertEqual(git(self.gate, "rev-parse", "--abbrev-ref", "HEAD"),
                         "HEAD")

    def test_a_dirty_tracked_file_in_the_gate_checkout_is_reset(self):
        path = os.path.join(self.gate, "tools/repo_shape.py")
        with open(path, encoding="utf-8") as f:
            original = f.read()
        write(path, "# edited in the gate\n")

        code, out, err = self.land()

        self.assertEqual(code, 0, err)
        with open(path, encoding="utf-8") as f:
            self.assertEqual(f.read(), original)
        self.assertEqual(git(self.gate, "status", "--porcelain",
                             "--untracked-files=no"), "")

    def test_a_missing_gate_checkout_is_made_at_origin_main(self):
        git(self.lane, "worktree", "remove", "--force", self.gate)

        # The fakes and main's land are gone with the checkout (the fixture's
        # origin/main has no land.py), so step 1 refuses after making it; the
        # checkout land made is what is asserted.
        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed:", err)
        self.assertIn("has no land.py", err)
        self.assertEqual(git(self.gate, "rev-parse", "HEAD"),
                         git(self.lane, "rev-parse", "origin/main"))
        common = ("rev-parse", "--path-format=absolute", "--git-common-dir")
        self.assertEqual(git(self.gate, *common), git(self.lane, *common))

    def test_a_plain_directory_at_the_gate_path_is_refused(self):
        git(self.lane, "worktree", "remove", "--force", self.gate)
        write(os.path.join(self.gate, "precious.txt"), "mine\n")

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed: cannot move "
                      + self.gate, err)
        self.assertTrue(os.path.exists(os.path.join(self.gate,
                                                    "precious.txt")))
        self.assertEqual(self.calls_of(), [])

    def test_a_checkout_of_another_repository_at_the_gate_path_is_refused(
            self):
        git(self.lane, "worktree", "remove", "--force", self.gate)
        git(self.home, "init", "-q", self.gate)

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed: cannot move "
                      + self.gate, err)
        self.assertIn("not a worktree of", err)
        self.assertEqual(self.calls_of(), [])

    def test_a_git_failure_moving_the_gate_quotes_its_stderr(self):
        lock = os.path.join(git(self.gate, "rev-parse", "--absolute-git-dir"),
                            "index.lock")
        write(lock, "")

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed: cannot move "
                      + self.gate + " to origin/main: ", err)
        self.assertIn("index.lock", err)
        self.assertEqual(self.calls_of(), [])

    def test_the_merge_lane_inputs_are_built_in_the_lane(self):
        code, out, err = self.land()

        self.assertEqual(code, 0, err)
        # The presubmit, then per merge_lane step: the build of merge_lane
        # (its runfiles hold the inputs), where bazel-bin is, where the
        # pinned guide is. The execution root is never asked.
        self.assertEqual(
            [c["argv"][1] for c in self.calls_of("bazel_gate")],
            ["test"] + ["build", "info", "cquery"] * 2)
        self.assertNotIn(
            "execution_root",
            [c["argv"][2] for c in self.calls_of("bazel_gate")
             if c["argv"][1] == "info"])

    def test_a_missing_test_graph_is_refused_at_step_4(self):
        os.remove(self.graph)

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 4 (check) failed:", err)
        self.assertIn(self.graph, err)
        self.assertEqual([c["argv"] for c in self.ran()], [self.PRESUBMIT])

    def test_the_pinned_guide_is_taken_from_the_runfiles_not_the_execroot(
            self):
        # In a real output base the execution root's symlink forest need not
        # hold the external repository (lane-11: execroot/_main/external/
        # +http_archive+google_styleguide/pyguide.md is absent, the file is
        # under output_base/external). A guide only at the execution root is
        # no answer; the runfiles tree is what `bazel run` gave merge_lane.
        os.remove(self.pinned)
        write(os.path.join(
            self.out,
            "exec/external/+http_archive+google_styleguide/cppguide.html"),
              "x\n")

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 4 (check) failed:", err)
        self.assertIn(self.pinned, err)
        self.assertEqual([c["argv"] for c in self.ran()], [self.PRESUBMIT])

    def test_a_file_at_the_gate_path_is_refused_at_step_1(self):
        git(self.lane, "worktree", "remove", "--force", self.gate)
        write(self.gate, "not a directory\n")

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed: cannot move "
                      + self.gate + " to origin/main: ", err)
        self.assertNotIn("Traceback", err)
        self.assertEqual(self.calls_of(), [])

    def test_a_dangling_symlink_at_the_gate_path_is_refused_at_step_1(self):
        git(self.lane, "worktree", "remove", "--force", self.gate)
        os.symlink(os.path.join(self.home, "nowhere"), self.gate)

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 1 (ancestor) failed: cannot move "
                      + self.gate + " to origin/main: ", err)
        self.assertTrue(os.path.islink(self.gate))
        self.assertEqual(self.calls_of(), [])

    def test_a_failing_build_of_the_inputs_is_refused_at_step_4(self):
        code, out, err = self.land(fail="build")

        self.assertEqual(code, 1)
        self.assertIn("land: step 4 (check) failed: building merge_lane's "
                      "inputs: exited with status 1", err)
        self.assertEqual(self.calls_of("merge_lane"), [])

    def test_the_old_way_past_is_gone(self):
        # A refusal of the gate itself is no bypass instruction: land repeats
        # what the check said and gives no way past it (russ, 2026-11-02:
        # "Why does land give instructions on how to bypass land?"). The
        # check runs main's copy of the gate from <lane>.gate, so a branch
        # that edits a gate source is checked by main's content and no way
        # past is for anybody to name.
        code, out, err = self.land(fail="check", gate=True)

        self.assertEqual(code, 1)
        # No answer (status 3), not a refusal of the tree: nobody is ejected.
        self.assertIn("land: step 4 (check) failed: exited with status 3", err)
        self.assertIn("is not main's", err)
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as src:
            self.assertEqual(json.load(src)["ejected"], [])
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
        self.assertIn("land: step 4 (check) failed: step-1 refused by "
                      "//tools/agents:merge_lane (exited with status 1)", err)
        self.assertNotIn("presubmit already passed through land", err)
        self.assertNotIn("then the same without --check for the merge.", err)

    def test_a_failing_merge_stops_at_step_5(self):
        code, out, err = self.land(fail="merge")

        self.assertEqual(code, 1)
        self.assertIn("land: step 5 (merge) failed: exited with status 1", err)
        self.assertEqual([call["argv"] for call in self.ran()],
                         [self.PRESUBMIT, self.CHECK, self.MERGE])
        self.assertNotIn("merged ", out)

    def origin_main(self):
        return git(self.main, "rev-parse", "main")

    def test_a_main_that_moves_again_after_the_regate_is_a_step_failure(self):
        # Only the hand-over of current_base is answered with "run land
        # again"; a second pre-admission move of step 1 is a step failure that
        # prints the rebase advice.
        def moved(number, name, lane_dir, log_path, branch, env):
            os.makedirs(os.path.dirname(log_path), exist_ok=True)
            raise land.MainMoved(number, name, "origin/main is not an "
                                 "ancestor of HEAD: " + land.REBASE_ADVICE,
                                 log_path)

        with mock.patch.object(land, "run_ancestor", moved), \
                mock.patch.object(land, "regate"):
            code, out, err = self.land()
        self.assertEqual(code, 1, out)
        self.assertIn("land: step 1 (ancestor) failed", err)
        self.assertIn(land.REBASE_ADVICE, err)
        self.assertNotIn("run land again\n", err.replace(
            land.REBASE_ADVICE + "\n", ""))

    def test_main_moving_before_admission_is_regated_once(self):
        base = git(self.lane, "rev-parse", "HEAD~1")
        batches = []
        execute = land.run_merge_lane

        def observe(*args, **kwargs):
            with open(args[-1], encoding="utf-8") as source:
                batches.append(json.load(source))
            return execute(*args, **kwargs)

        with mock.patch.object(land, "run_merge_lane", observe):
            code, out, err = self.land(move=1)
        self.assertEqual((code, err), (0, ""))
        calls = self.ran()
        self.assertEqual([c["argv"] for c in calls[:2]],
                         [self.PRESUBMIT, self.PRESUBMIT])
        self.assertEqual(len(calls), 4)
        self.assertEqual(batches[0], batches[1])
        self.assertEqual(batches[0]["base"], self.origin_main())
        member = batches[0]["members"][0]
        self.assertEqual(member["parent"], self.origin_main())
        self.assertEqual(git(self.lane, "rev-parse", "HEAD~1"), base)
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"), member["tip"])
        self.assertNotEqual(member["integrated"], member["tip"])
        self.assertEqual(git(self.gate, "rev-parse", "HEAD"),
                         self.origin_main())
        tree = git(os.path.join(self.env.lanes_root, land.QUEUE_TREE),
                   "rev-parse", member["integrated"] + "^{tree}")
        entries = review_verdict.read_entries(self.dashboard, tree)
        self.assertTrue(entries)
        for entry in entries:
            self.assertEqual(entry["rebased_from"], member["tip"])

    def test_repeated_moves_keep_only_final_pass_and_backed_trailers(self):
        tested = []
        submit, merge = land.run_presubmit, land.run_merge_lane

        def observe_test(number, name, repo, log):
            self.assertFalse(self.lock_is_taken())
            tested.append(git(repo, "rev-parse", "HEAD"))
            return submit(number, name, repo, log)

        def observe_merge(*args, **kwargs):
            self.assertEqual(len(tested), 3)
            with open(args[-1], encoding="utf-8") as source:
                batch = json.load(source)
            member = batch["members"][0]
            self.assertEqual(member["integrated"], tested[-1])
            self.assertEqual(batch["base"], self.origin_main())
            message = git(args[2], "log", "-1", "--format=%B", tested[-1])
            for trailer in TRAILERS.splitlines():
                self.assertIn(trailer, message)
            tree = git(args[2], "rev-parse", tested[-1] + "^{tree}")
            entries = review_verdict.read_entries(self.dashboard, tree)
            self.assertEqual({e["role"] for e in entries},
                             {"dcfs-reviewer", STYLE})
            self.assertTrue(all(e["rebased_from"] == member["tip"]
                                for e in entries))
            return merge(*args, **kwargs)

        with mock.patch.object(land, "run_presubmit", observe_test):
            with mock.patch.object(land, "run_merge_lane", observe_merge):
                code, out, err = self.land(move=2)
        self.assertEqual((code, err), (0, ""), out)
        self.assertEqual(len(set(tested)), 3)
        self.assertEqual(out.count("land: invalidated batch"), 2)
        for trailer in TRAILERS.splitlines():
            self.assertIn("land: review: " + trailer, out)
            self.assertIn(trailer, self.message())

    def assert_not_rebased(self, base, tip=None):
        """The branch is still on its old base, checked out, tree clean.
        With `tip` (a refusal of step 1, before step 2 can rewrite anything)
        the branch is exactly that commit; without it (a later refusal) land's
        own step-2 rewrite of the tip's message is the only change, so the
        parent is compared."""
        self.assertEqual(git(self.lane, "rev-parse", "step-1~1"), base)
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"),
                         git(self.lane, "rev-parse", "step-1"))
        if tip is not None:
            self.assertEqual(git(self.lane, "rev-parse", "step-1"), tip)
        self.assertEqual(git(self.lane, "status", "--porcelain"), "")

    def test_a_conflicting_regate_is_refused_and_changes_nothing(self):
        base = git(self.lane, "rev-parse", "HEAD~1")

        code, out, err = self.land(move=1, move_path=".gitignore")

        self.assertEqual(code, 1)
        self.assertIn("batch rebase conflicted: step-1", err)
        self.assertEqual([call["argv"] for call in self.ran()],
                         [self.PRESUBMIT])
        self.assert_not_rebased(base)
        self.assertEqual(git(self.lane, "status", "--porcelain"), "")

    def test_a_regate_whose_verdicts_cannot_be_carried_is_refused(self):
        base = git(self.lane, "rev-parse", "HEAD~1")
        error = review_verdict.RecordError("the patch differs")

        with mock.patch.object(review_verdict, "rebased_entries",
                               side_effect=error):
            code, out, err = self.land(move=1)

        self.assertEqual(code, 1)
        self.assertIn("step 2 (review) failed: the patch differs", err)
        self.assert_not_rebased(base)
        self.assertEqual([call["argv"] for call in self.ran()],
                         [self.PRESUBMIT])

    def test_a_record_that_cannot_be_written_restores_the_branch(self):
        base = git(self.lane, "rev-parse", "HEAD~1")

        with mock.patch.object(review_verdict, "write_entry",
                               side_effect=OSError("No space left")):
            code, out, err = self.land(move=1)

        self.assertEqual(code, 1)
        self.assertIn("step 2 (review) failed: No space left", err)
        self.assert_not_rebased(base)

    def test_main_moving_again_after_invalidation_retests_and_lands(self):
        base = git(self.lane, "rev-parse", "HEAD~1")
        code, out, err = self.land(move=2)
        # Bounded Move eventually stops: GoodLands, not a one-regate limit.
        self.assertEqual((code, err), (0, ""))
        self.assertEqual([call["argv"] for call in self.ran()[:3]],
                         [self.PRESUBMIT] * 3)
        self.assertEqual(len(self.ran()), 5)
        self.assertEqual(git(self.lane, "rev-parse", "HEAD~1"), base)
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"),
                         git(self.lane, "rev-parse", "step-1"))
        self.assertEqual(git(self.lane, "status", "--porcelain"), "")
        self.assertTrue(review_verdict.read_entries(
            self.dashboard, git(self.lane, "rev-parse", "HEAD^{tree}")))

    def lock_file(self):
        return land.lock_path(self.env)

    def test_the_land_lock_is_held_from_the_check_to_the_merge(self):
        # Messages 588 and 589: a land that has passed its checks must not
        # lose to another land, so the check and the merge run one land at a
        # time; the presubmit, the long part, runs outside the lock. The
        # lock is the kernel's flock: it goes with the process, a SIGKILL
        # included.
        seen = []
        merge_lane, presubmit = land.run_merge_lane, land.run_presubmit

        def merge(*args, **kwargs):
            seen.append(("merge_lane", self.lock_is_taken()))
            return merge_lane(*args, **kwargs)

        def submit(*args, **kwargs):
            seen.append(("presubmit", self.lock_is_taken()))
            return presubmit(*args, **kwargs)

        with mock.patch.object(land, "run_merge_lane", merge):
            with mock.patch.object(land, "run_presubmit", submit):
                code, out, err = self.land()

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(seen, [("presubmit", False), ("merge_lane", True),
                                ("merge_lane", True)])
        self.assertFalse(self.lock_is_taken())
        # What the lock costs is measured on every land.
        self.assertRegex(out, r"land: held the land lock for [0-9.]+s")

    def test_an_invalidated_run_retests_outside_the_land_lock(self):
        seen = []
        presubmit = land.run_presubmit

        def submit(*args, **kwargs):
            seen.append(self.lock_is_taken())
            return presubmit(*args, **kwargs)

        with mock.patch.object(land, "run_presubmit", submit):
            code, out, err = self.land(move=1)

        self.assertEqual((code, err), (0, ""))
        # Invalidate releases the land lock before StartTest on the new base.
        self.assertEqual(seen, [False, False])

    def lock_is_taken(self):
        """Whether another open file description cannot take the lock."""
        with open(self.lock_file(), "a", encoding="utf-8") as handle:
            try:
                fcntl.flock(handle.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                return True
            return False

    def test_the_hand_over_happens_before_the_lock_is_taken(self):
        # hand_over execs: Python's contexts do not unwind through a real
        # exec, and a lock held across it would be dropped with the old
        # image (the file is close-on-exec) and taken again by the new one.
        # The lock is taken at step 4, after the hand-over, so nothing execs
        # under it.
        held = []
        reexec = self.reexec

        def exec_(*argv):
            held.append(self.lock_is_taken())
            return reexec(*argv)

        stale = {name: b"an older main's" for name in land.SELF_FILES}
        with mock.patch.object(land, "STARTED_WITH", stale):
            with mock.patch.object(self, "reexec", exec_):
                self.land()

        self.assertEqual(held, [False])

    def test_a_process_a_step_leaves_behind_does_not_keep_the_lock(self):
        # flock(2): the lock belongs to the open file description, which a
        # child gets only if the descriptor is passed on. Python opens it
        # non-inheritable (PEP 446) and subprocess closes descriptors
        # (close_fds=True), so either mechanism keeps it from a long-lived
        # process that a step started (the merge child of F587); the test
        # guards the outcome, not which of the two does it.
        pid_file = os.path.join(self.out, "grandchild.pid")
        os.mkfifo(pid_file + ".fifo")
        # The writer keeps the child reading until the test closes it.
        writer = os.open(pid_file + ".fifo", os.O_RDWR)
        self.addCleanup(os.close, writer)

        code, out, err = self.land(grandchild=pid_file)

        with open(pid_file, encoding="utf-8") as f:
            pid = int(f.read())
        self.addCleanup(self.kill, pid)
        os.kill(pid, 0)
        self.assertEqual((code, err), (0, ""))
        self.assertFalse(self.lock_is_taken())

    @staticmethod
    def kill(pid):
        try:
            os.kill(pid, signal.SIGKILL)
        except ProcessLookupError:
            pass

    def test_a_move_found_at_step_1_hands_over_before_the_rebase(self):
        # Step 1 has fetched, so a stale land.py would judge the rebase and
        # the carried verdicts: the hand-over comes first, and main's copy
        # does the regate.
        commit(self.main, "1.4: main work", name="other")
        tip = git(self.lane, "rev-parse", "HEAD")
        at_exec = []
        reexec = self.reexec

        def exec_(*argv):
            at_exec.append(git(self.lane, "rev-parse", "HEAD"))
            return reexec(*argv)

        stale = {name: b"an older main's" for name in land.SELF_FILES}
        with mock.patch.object(land, "STARTED_WITH", stale):
            with mock.patch.object(self, "reexec", exec_):
                self.land()

        self.assertEqual(at_exec, [tip])
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"), tip)

    def test_a_move_that_changed_main_s_land_hands_over_after_the_lock(self):
        # Ritchie's K1 lost two ~100 min presubmits to a refusal here
        # (Main, msg 624): a land that passed its presubmit and finds main's
        # land changed at the lock lets the lock go and execs main's land,
        # which regates (rebase, the presubmit again on the warm cache) and
        # merges. The exec would drop the lock, so it comes after it.
        base = git(self.lane, "rev-parse", "HEAD~1")
        at_exec = []
        reexec = self.reexec

        def exec_(*argv):
            at_exec.append(self.lock_is_taken())
            return reexec(*argv)

        with mock.patch.object(self, "reexec", exec_):
            code, out, err = self.land(move=1,
                                       move_path="tools/agents/land.py")

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(at_exec, [False])
        # The old copy ran the presubmit and nothing after it: no check and
        # no merge before the exec.
        self.assertEqual([call["argv"] for call in self.ran()],
                         [self.PRESUBMIT])
        self.assertEqual(len(self.execs), 1)
        self.assertIn("land.py", self.execs[0][1][2])
        # Not rebased by the old copy (step 2's trailer rewrite changed
        # only the tip).
        self.assertEqual(git(self.lane, "rev-parse", "HEAD~1"), base)
        self.assertFalse(self.lock_is_taken())

    def test_a_main_that_is_the_same_land_again_is_refused_not_looped(self):
        # Main's land changed at the lock and was changed back before the
        # hand-over looked: the exec has no reason to happen. Say so and stop
        # (run land again); never exec to the same bytes.
        with mock.patch.object(land, "same_land_as_main",
                               return_value=False):
            code, out, err = self.land(move=1)

        self.assertEqual(code, 1)
        self.assertIn("main's land is the one this process started on "
                      "again", err)
        self.assertEqual(self.execs, [])
        self.assertFalse(self.lock_is_taken())

    def test_a_hand_over_says_main_s_land_changed(self):
        with mock.patch.object(land, "queue_base", return_value="base"), \
                mock.patch.object(land, "same_land_as_main",
                                  return_value=False):
            with self.assertRaises(land.SourceMoved) as raised:
                land.current_base(self.lane, None)

        self.assertEqual(raised.exception.why, land.HAND_OVER)
        self.assertIn("land.py changed", land.HAND_OVER)

    def test_the_review_step_truncates_its_log(self):
        log = os.path.join(self.lane, land.STEP_LOG % land.REVIEW)
        os.makedirs(os.path.dirname(log), exist_ok=True)
        with open(log, "w", encoding="utf-8") as f:
            f.write("an earlier land's line\n")

        code, out, err = self.land()

        self.assertEqual((code, err), (0, ""))
        with open(log, encoding="utf-8") as f:
            self.assertNotIn("an earlier land's line", f.read())

    def test_a_batch_rebase_conflict_after_invalidation_fails_at_presubmit(
            self):
        base = git(self.lane, "rev-parse", "HEAD~1")

        code, out, err = self.land(move=1, move_path=".gitignore")

        # Invalidate drops the check; construction on the new base conflicts.
        self.assertIn("step 3 (presubmit) failed: batch rebase conflicted", err)
        self.assertNotIn("step 5", err)
        self.assert_not_rebased(base)

    def test_a_dirty_tree_under_the_lock_is_named_not_called_a_conflict(
            self):
        base = git(self.lane, "rev-parse", "HEAD~1")
        presubmit = land.run_presubmit

        def dirty(*args, **kwargs):
            presubmit(*args, **kwargs)
            tracked = git(self.lane, "ls-files").splitlines()[0]
            with open(os.path.join(self.lane, tracked), "a",
                      encoding="utf-8") as f:
                f.write("edited while the presubmit ran\n")

        with mock.patch.object(land, "run_presubmit", dirty):
            code, out, err = self.land(move=1)

        self.assertEqual(code, 1)
        self.assertIn("the tree is not clean", err)
        self.assertNotIn("conflicted", err)
        self.assertEqual(git(self.lane, "rev-parse", "step-1~1"), base)

    def test_the_land_lock_is_let_go_when_a_step_fails(self):
        code, out, err = self.land(fail="merge")

        self.assertEqual(code, 1)
        self.assertFalse(self.lock_is_taken())
        # A failure before the lock never takes it.
        code, out, err = self.land(fail="presubmit")
        self.assertNotIn("land lock", out)

    def test_a_land_waits_for_the_land_before_it_and_says_so(self):
        os.makedirs(self.env.lanes_root, exist_ok=True)
        other = open(self.lock_file(), "a", encoding="utf-8")
        self.addCleanup(other.close)
        fcntl.flock(other.fileno(), fcntl.LOCK_EX)
        blocked = threading.Event()
        calls = []

        def flock(fd, how):
            # The land's blocking call: signal it, then block in the kernel
            # (a hang is ended by the Bazel timeout).
            calls.append(how)
            if how == fcntl.LOCK_EX:
                blocked.set()
            return fcntl.flock(fd, how)

        result = []
        out, err = io.StringIO(), io.StringIO()

        def run():
            result.append(land.main(
                ["--lane", "3", "--branch", "step-1"], env=self.env,
                stdout=out, stderr=err, reexec=self.reexec, flock=flock))

        wanted = {"LAND_FAKE_CALLS": self.calls, "LAND_FAKE_OUT": self.out,
                  "LAND_FAKE_LANE": self.lane}
        with mock.patch.dict(os.environ, wanted):
            thread = threading.Thread(target=run)
            thread.start()
            blocked.wait()
            # Past the presubmit, not past the lock: the check has not run.
            self.assertIn("land: step 3 (presubmit) done", out.getvalue())
            self.assertNotIn("land: step 4", out.getvalue())
            self.assertIn("land: waiting for the land lock", out.getvalue())
            self.assertEqual([call["argv"] for call in self.ran()],
                             [self.PRESUBMIT])
            fcntl.flock(other.fileno(), fcntl.LOCK_UN)
            thread.join()

        self.assertEqual((result, err.getvalue()), ([0], ""))
        # The runner's lock, free, then the land lock, taken.
        self.assertEqual(calls, [fcntl.LOCK_EX | fcntl.LOCK_NB,
                                 fcntl.LOCK_EX | fcntl.LOCK_NB,
                                 fcntl.LOCK_EX])
        self.assertEqual([call["argv"] for call in self.ran()],
                         [self.PRESUBMIT, self.CHECK, self.MERGE])

    WAIT_LINE = (
        "land: waiting for the queue's runner, another land: it tests %s. "
        "If this land ends, its commit stays queued and is tested with its "
        "batch while a land runs the queue, as long as its lane stays "
        "clean, on that branch and at that tip: run land again only with "
        "the tip unchanged\n")

    def test_a_land_that_waits_for_the_runner_says_what_it_waits_for(self):
        # F1384: a land whose commit another land's batch holds waited on
        # the runner's lock for hours and printed nothing, and was taken
        # for hung.
        runner = self.env.path("merge_queue.runner.lock")
        os.makedirs(os.path.dirname(runner), exist_ok=True)
        other = open(runner, "a", encoding="utf-8")
        self.addCleanup(other.close)
        fcntl.flock(other.fileno(), fcntl.LOCK_EX)
        out, err = io.StringIO(), io.StringIO()
        said = []

        def flock(fd, how):
            # The land's blocking call for the runner's lock: what the land
            # has said by then is kept, and the other runner's lock is
            # released, so the call returns.
            if how == fcntl.LOCK_EX and os.path.samestat(
                    os.fstat(fd), os.stat(runner)):
                said.append(out.getvalue())
                fcntl.flock(other.fileno(), fcntl.LOCK_UN)
            return fcntl.flock(fd, how)

        wanted = {"LAND_FAKE_CALLS": self.calls, "LAND_FAKE_OUT": self.out,
                  "LAND_FAKE_LANE": self.lane}
        with mock.patch.dict(os.environ, wanted):
            code = land.main(
                ["--lane", "3", "--branch", "step-1"], env=self.env,
                stdout=out, stderr=err, reexec=self.reexec, flock=flock)

        self.assertEqual((code, err.getvalue()), (0, ""), out.getvalue())
        self.assertEqual(len(said), 1)
        self.assertIn(self.WAIT_LINE % (
            "no batch now (none started, or a member of its batch was "
            "dropped)"), said[0])

    def test_a_waiting_land_names_every_member_of_the_batch_under_test(self):
        with land.queue_transaction(self.env, land.QUEUE_BATCH_SIZE) as state:
            state.enqueue("70", "step-9", "a" * 40)
            state.enqueue("71", "step-4", "c" * 40)
            state.start_test("b" * 40)

        self.assertEqual(
            land.runner_wait_line(self.env),
            self.WAIT_LINE % (
                "the batch of lane-70 step-9, lane-71 step-4 on "
                "bbbbbbbbbbbb"))

    def test_a_waiting_land_names_no_batch_after_a_member_is_dropped(self):
        # A member of the batch under test that is dropped, here with no
        # new tip, leaves the queue naming no batch while its runner may
        # still be testing it.
        with land.queue_transaction(self.env, land.QUEUE_BATCH_SIZE) as state:
            state.enqueue("70", "step-9", "a" * 40)
            state.start_test("b" * 40)
            state.invalidate("b" * 40, {"70": None})

        self.assertEqual(
            land.runner_wait_line(self.env),
            self.WAIT_LINE % (
                "no batch now (none started, or a member of its batch was "
                "dropped)"))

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
        # docs/rules/style/commit-body.md: the final trailer block includes
        # it; land writes its own trailers ahead of it in that block.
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

    def eject_own_member(self):
        """A land whose singleton fails //pkg:broken: step-1 is ejected.

        The failure is that land's alone: the next land names no failing
        path, and its presubmit passes."""
        return self.land(bad_path="tools/agents/bazel_gate.py")

    def member(self):
        """The queue's identity of step-1 at the lane's HEAD."""
        return {"lane": "3", "branch": "step-1",
                "tip": git(self.lane, "rev-parse", "HEAD")}

    def unwrite(self, member):
        """What land.unwrite_trailers prints for `member`."""
        os.makedirs(os.path.join(self.lane, land.LOG_DIR), exist_ok=True)
        out = io.StringIO()
        land.unwrite_trailers(self.env, self.lane, member, out)
        return out.getvalue()

    def typed_tip(self):
        """step-1's member after its tip is given a trailer typed by hand.

        The commit carries a trailer and no land queued it.
        """
        git(self.lane, "commit", "-q", "--amend", "-m",
            "1.2: the fake gate\n\n"
            "Reviewed-By: someone (dcfs-reviewer, MERGE)")
        return self.member()

    def test_an_ejected_tip_loses_the_trailers_land_wrote(self):
        # F1360: the tip land gave its trailers did not land, and a commit
        # on top would leave them on an earlier commit, where a rebase
        # makes them ones no record of its tree gives.
        before = git(self.lane, "log", "-1", "--format=%T %P %B", "HEAD")
        written = self.message() + "\n\n" + TRAILERS

        code, out, err = self.eject_own_member()

        self.assertEqual(code, 1)
        self.assertEqual(git(self.lane, "log", "-1", "--format=%T %P %B",
                             "HEAD"), before)
        tip = git(self.lane, "rev-parse", "HEAD")
        self.assertIn("land: review: the tip is %s, was " % tip[:12], out)
        self.assertIn("without the Reviewed-By trailers", out)
        # The commit land queued is still there, with its trailers.
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as src:
            (ejected,) = json.load(src)["ejected"]
        self.assertEqual(ejected["tip"], tip)
        self.assertEqual(git(self.lane, "log", "-1", "--format=%B",
                             "HEAD@{1}"), written)

    def test_a_fix_on_an_ejected_tip_lands_after_main_moves(self):
        self.eject_own_member()
        commit(self.lane, "1.2: the fix", name="fix")
        self.review_both()
        commit(self.main, "1.9: main moves", name="moved")

        code, out, err = self.land(real_merge=True)

        self.assertEqual((code, err), (0, ""), out)
        git(self.main, "cat-file", "-e", "HEAD:fix")

    def test_an_unchanged_retry_of_an_ejected_tip_is_refused_as_before(self):
        # Main, 2026-12-04: "a trailer strip mustn't be a way round" the
        # queue's refusal of a commit it ejected.
        self.eject_own_member()
        ran = len(self.ran())

        code, out, err = self.land()

        # The rewritten tip answers with the receipt of the commit it was.
        self.assertEqual(code, 1, out)
        self.assertIn("land: step 3 (presubmit) failed: step-1 failed "
                      "//pkg:broken; log ", err)
        self.assertEqual(len(self.ran()), ran)

    def test_a_tip_still_in_the_queue_keeps_its_trailers(self):
        # An infrastructure failure ejects nothing: the queue still holds
        # the commit, by the id it has with its trailers.
        written = self.message() + "\n\n" + TRAILERS

        code, out, err = self.land(fail="presubmit")

        self.assertEqual(code, 1)
        self.assertEqual(self.message(), written)

    def test_a_landed_tip_whose_receipt_is_gone_keeps_its_trailers(self):
        # Receipts are pruned (write_queue_outcome): that a commit landed
        # is read from main as well, or a commit main holds is rewritten.
        self.assertEqual(self.land(real_merge=True)[0], 0)
        member = self.member()
        os.unlink(land.queue_outcome_path(self.env, member))

        said = self.unwrite(member)

        self.assertEqual((git(self.lane, "rev-parse", "HEAD"), said),
                         (member["tip"], ""))

    def test_a_tip_no_land_queued_is_not_rewritten(self):
        # A land that fails before its step 2 passes wrote nothing on its
        # commit: a trailer on that commit is its author's, here one that
        # step 2 finds no verdict for.
        self.assertEqual(self.land()[0], 0)
        commit(self.lane, "1.2: more", name="more")
        tip = self.typed_tip()["tip"]

        code, out, err = self.land()

        self.assertEqual(code, 1)
        self.assertIn("land: step 2 (review) failed: ", err)
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"), tip)

    def test_only_a_branch_checked_out_at_the_tip_is_rewritten(self):
        member = self.typed_tip()
        git(self.lane, "checkout", "-q", "-b", "other")

        said = self.unwrite(member)

        self.assertEqual((git(self.lane, "rev-parse", "step-1"), said),
                         (member["tip"], ""))
        git(self.lane, "checkout", "-q", "step-1")
        commit(self.lane, "1.2: more", name="more")
        head = git(self.lane, "rev-parse", "HEAD")

        said = self.unwrite(member)

        self.assertEqual((git(self.lane, "rev-parse", "HEAD"), said),
                         (head, ""))

    def test_a_stripped_tips_receipt_and_log_move_to_its_new_id(self):
        # One receipt, not two: a second would take another of the few
        # places receipts are kept in, and the old one's log would go
        # with the old one.
        self.eject_own_member()

        tip = git(self.lane, "rev-parse", "HEAD")
        self.assertEqual(
            sorted(os.listdir(self.env.path("merge_queue_results"))),
            [tip + ".json", tip + ".log"])

    def test_a_strip_that_cannot_move_the_receipt_puts_the_tip_back(self):
        # A receipt that cannot move puts the branch back, and land says
        # the tip keeps its trailers.
        written = self.message() + "\n\n" + TRAILERS
        results = self.env.path("merge_queue_results")
        rewrite_tip = land.rewrite_tip

        def then_close_the_receipts(*args):
            moved = rewrite_tip(*args)
            if not args[-1]:  # the strip, which writes no trailers
                os.chmod(results, 0o500)
                self.addCleanup(os.chmod, results, 0o700)
            return moved

        with mock.patch.object(land, "rewrite_tip", then_close_the_receipts):
            code, out, err = self.eject_own_member()

        self.assertEqual(code, 1)
        self.assertIn("land: the tip keeps its Reviewed-By trailers: ", err)
        self.assertNotIn("without the Reviewed-By trailers", out)
        self.assertEqual(self.message(), written)
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as src:
            (ejected,) = json.load(src)["ejected"]
        self.assertEqual(ejected["tip"], git(self.lane, "rev-parse", "HEAD"))
        self.assertEqual(sorted(os.listdir(results)),
                         [ejected["tip"] + ".json", ejected["tip"] + ".log"])

    def ejected_tip(self):
        with open(self.env.path(land.QUEUE_RECORD), encoding="utf-8") as src:
            (ejected,) = json.load(src)["ejected"]
        return ejected["tip"]

    def test_a_strip_that_is_interrupted_puts_the_tip_back(self):
        # An interrupt is no OSError: the undo runs for whatever ends the
        # strip, and puts the branch back before anything that can fail.
        written = self.message() + "\n\n" + TRAILERS

        def interrupted(env, member, renamed):
            raise KeyboardInterrupt

        with (mock.patch.object(land, "move_queue_outcome", interrupted),
                self.assertRaises(KeyboardInterrupt)):
            self.eject_own_member()

        self.assertEqual(self.message(), written)
        self.assertEqual(self.ejected_tip(),
                         git(self.lane, "rev-parse", "HEAD"))

    def test_a_receipt_that_cannot_be_put_back_does_not_keep_the_tip(self):
        # The queue's file cannot be written after the receipt moved, and
        # then the receipt cannot be moved back either (a full disk fails
        # both): the branch still returns to the id the queue knows, and
        # land says what it could not undo.
        written = self.message() + "\n\n" + TRAILERS
        move, write_json = land.move_queue_outcome, land.premerge.write_json
        moved = []

        def once(env, member, renamed):
            if moved:
                raise OSError("no space left to move it back")
            moved.append(renamed["tip"])
            move(env, member, renamed)

        def no_queue_write(path, value):
            if moved and path == self.env.path(land.QUEUE_RECORD):
                raise OSError("no space left for the queue")
            return write_json(path, value)

        with (mock.patch.object(land, "move_queue_outcome", once),
                mock.patch.object(land.premerge, "write_json",
                                  no_queue_write)):
            code, out, err = self.eject_own_member()

        self.assertEqual(code, 1)
        self.assertIn("land: the tip keeps its Reviewed-By trailers: no "
                      "space left for the queue", err)
        self.assertIn("land: review: the receipt stays at %s: no space left "
                      "to move it back" % moved[0][:12], out)
        self.assertEqual(self.message(), written)
        self.assertEqual(self.ejected_tip(),
                         git(self.lane, "rev-parse", "HEAD"))

    def test_an_undo_that_cannot_move_the_branch_back_says_so(self):
        # The branch moved on between the strip and its undo (a commit on
        # top), so the undo's update-ref is refused: the branch is not at
        # the commit with the trailers, and land must not say that it is.
        calls = []

        def fails_after_a_commit(env, member, renamed):
            calls.append(renamed["tip"])
            if len(calls) == 1:
                commit(self.lane, "1.2: meanwhile", name="meanwhile")
                raise OSError("no space left")

        with mock.patch.object(land, "move_queue_outcome",
                               fails_after_a_commit):
            code, out, err = self.eject_own_member()

        self.assertEqual(code, 1)
        self.assertNotIn("keeps its Reviewed-By trailers", err)
        self.assertIn("land: the strip of the trailers was not undone: the "
                      "branch is no longer at %s" % calls[0][:12], err)
        self.assertEqual(git(self.lane, "log", "-1", "--format=%s"),
                         "1.2: meanwhile")

    def test_an_undo_refused_with_no_log_to_write_still_says_so(self):
        # The undo's update-ref is refused (a commit on top) and the
        # step's log cannot be written either: the log's failure must not
        # stand in for git's, or land says the tip keeps its trailers.
        log = os.path.join(self.lane, land.STEP_LOG % land.REVIEW)
        calls = []

        def fails_after_a_commit(env, member, renamed):
            calls.append(renamed["tip"])
            if len(calls) == 1:
                commit(self.lane, "1.2: meanwhile", name="meanwhile")
                os.chmod(log, 0o400)
                self.addCleanup(os.chmod, log, 0o600)
                raise OSError("no space left")

        with mock.patch.object(land, "move_queue_outcome",
                               fails_after_a_commit):
            code, out, err = self.eject_own_member()

        self.assertEqual(code, 1)
        self.assertNotIn("keeps its Reviewed-By trailers", err)
        self.assertIn("land: the strip of the trailers was not undone", err)

    def test_an_undo_whose_git_cannot_run_says_it_was_not_undone(self):
        # The undo's git cannot be started: the branch is not put back,
        # and land must not say that the tip keeps its trailers.
        run = land.subprocess.run
        move = land.move_queue_outcome
        calls = []

        def no_git_for_the_undo(argv, *args, **kwargs):
            if "land: the strip of the trailers is undone" in argv:
                raise OSError("no git")
            return run(argv, *args, **kwargs)

        def fails_once(env, member, renamed):
            calls.append(renamed["tip"])
            if len(calls) == 1:
                raise OSError("no space left")
            return move(env, member, renamed)

        with (mock.patch.object(land, "move_queue_outcome", fails_once),
                mock.patch.object(land.subprocess, "run",
                                  no_git_for_the_undo)):
            code, out, err = self.eject_own_member()

        self.assertEqual(code, 1)
        self.assertNotIn("keeps its Reviewed-By trailers", err)
        self.assertIn("land: the strip of the trailers was not undone", err)

    def test_an_undo_with_an_unreadable_queue_file_undoes_nothing(self):
        # Whether the queue's file holds the new id decides the undo. A
        # file that cannot be read is no answer: nothing is put back, and
        # land names both ids.
        old = []
        calls = []

        def fails_and_spoils_the_queue(env, member, renamed):
            calls.append(renamed["tip"])
            if len(calls) == 1:
                old.append(member["tip"])
                with open(self.env.path(land.QUEUE_RECORD), "w",
                          encoding="utf-8") as record:
                    record.write("{")
                raise OSError("no space left")

        with mock.patch.object(land, "move_queue_outcome",
                               fails_and_spoils_the_queue):
            code, out, err = self.eject_own_member()

        self.assertEqual(code, 1)
        self.assertNotIn("keeps its Reviewed-By trailers", err)
        self.assertIn(
            "land: the strip of the trailers was not undone: the queue's "
            "file could not be read, so nothing was put back: the branch "
            "is at %s, and the queue knew the commit as %s"
            % (calls[0][:12], old[0][:12]), err)
        self.assertEqual(git(self.lane, "rev-parse", "HEAD"), calls[0])

    def test_an_undo_of_a_strip_runs_under_the_queues_lock(self):
        # No admission may see the branch at the stripped id while the
        # queue knows the other one.
        undo, move = land.undo_strip, land.move_queue_outcome
        held, calls = [], []

        def refused_once(env, member, renamed):
            calls.append(renamed["tip"])
            if len(calls) == 1:
                raise OSError("no space left")
            move(env, member, renamed)

        def probing(*args):
            with open(self.env.path("lock"), "a", encoding="utf-8") as lock:
                try:
                    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                except BlockingIOError:
                    held.append(True)
            return undo(*args)

        with (mock.patch.object(land, "move_queue_outcome", refused_once),
                mock.patch.object(land, "undo_strip", probing)):
            code, out, err = self.eject_own_member()

        self.assertIn("land: the tip keeps its Reviewed-By trailers", err)
        self.assertEqual(held, [True])

    def test_an_interrupt_after_the_queue_is_written_undoes_nothing(self):
        # The queue's file holds the stripped id: putting the branch and
        # the receipt back would leave the queue knowing a commit the
        # branch is not at, and a retry of the old one unrefused.
        move, write_json = land.move_queue_outcome, land.premerge.write_json
        moved = []

        def noted(env, member, renamed):
            move(env, member, renamed)
            moved.append(renamed["tip"])

        def then_interrupted(path, value):
            write_json(path, value)
            if moved and path == self.env.path(land.QUEUE_RECORD):
                raise KeyboardInterrupt

        with (mock.patch.object(land, "move_queue_outcome", noted),
                mock.patch.object(land.premerge, "write_json",
                                  then_interrupted),
                self.assertRaises(KeyboardInterrupt)):
            self.eject_own_member()

        self.assertEqual(git(self.lane, "rev-parse", "HEAD"), moved[0])
        self.assertEqual(self.ejected_tip(), moved[0])
        self.assertEqual(
            sorted(os.listdir(self.env.path("merge_queue_results"))),
            [moved[0] + ".json", moved[0] + ".log"])

    def test_a_receipt_that_cannot_be_written_anew_stays_whole(self):
        # The new receipt is written before the log moves: a failure
        # leaves the old receipt beside the log it names.
        self.eject_own_member()
        member = self.member()
        results = self.env.path("merge_queue_results")
        before = sorted(os.listdir(results))

        def refused(path, value):
            raise OSError("no space left")

        with (mock.patch.object(land.premerge, "write_json", refused),
                self.assertRaises(OSError)):
            land.move_queue_outcome(self.env, member,
                                    dict(member, tip="b" * 40))

        self.assertEqual(sorted(os.listdir(results)), before)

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


class RandomFollowupsTest(unittest.TestCase):
    """land's followups check never lets a row of main be lost (F856): random
    shapes of main's rows (one file or one file per row) and of the branch's
    (rows dropped, added, repeated, moved between the layouts, issued or
    not), judged against the rule written out from the sets. The seed of a
    failing draw is in the failure message: SEEDS replays it."""

    SEEDS = range(20261113, 20261113 + 60)
    HEADER = "id\tdate\towner\ttrigger\twhat\tstatus\n"

    def row(self, row_id):
        return "%s\t2026-11-08\tx\ty\tz\topen\n" % row_id

    def lay_out(self, repo, ids, single):
        """The rows `ids` (a list: a repeat is a repeated line, possible
        only in the single file) in the tree of `repo`."""
        git(repo, "rm", "-rq", "--ignore-unmatch", "docs/plan/followups",
            "docs/plan/followups.tsv")
        if single:
            write(os.path.join(repo, "docs/plan/followups.tsv"),
                  self.HEADER + "".join(self.row(i) for i in ids))
        for row_id in () if single else ids:
            write(os.path.join(repo, "docs/plan/followups", row_id + ".tsv"),
                  self.row(row_id))
        git(repo, "add", "-A")
        git(repo, "commit", "-q", "--allow-empty", "-m", "1.3: rows")

    def draw(self, rng):
        """(main's rows, main single, the branch's rows, branch single,
        issued numbers)."""
        main = sorted(rng.sample(range(1, 21), rng.randint(1, 10)))
        main_single = rng.random() < .5
        branch = [n for n in main if rng.random() > .15]
        fresh = [n for n in range(1, 31) if n not in main]
        added = rng.sample(fresh, rng.randint(0, 3))
        branch += added
        single = rng.random() < (.8 if main_single else .15)
        if single and branch and rng.random() < .3:
            branch.append(rng.choice(branch))
        issued = [n for n in added if rng.random() < .7]
        return main, main_single, branch, single, issued

    def problem(self, seed):
        """(land's answer, whether the rule refuses, main's rows the branch
        lost, a line naming the draw) for the draw of `seed`."""
        rng = random.Random(seed)
        main, main_single, branch, single, issued = self.draw(rng)
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        repo = os.path.join(tmp.name, "repo")
        os.makedirs(repo)
        git(repo, "init", "-q", "-b", "main")
        self.lay_out(repo, ["F%d" % n for n in main], main_single)
        git(repo, "update-ref", "refs/remotes/origin/main", "HEAD")
        self.lay_out(repo, ["F%d" % n for n in branch], single)
        dashboard = os.path.join(tmp.name, "dashboard")
        write(os.path.join(dashboard, "f_numbers.issued"),
              "".join("F%d\n" % n for n in issued))
        env = land.dashboard_lanes.Env(
            dashboard_dir=dashboard, lanes_root=tmp.name, agents_dir="",
            proc_root="/proc")
        log = os.path.join(tmp.name, "log")
        problem = land.followups_ids_problem("1", "ancestor", repo, log, env)
        lost = sorted(set(main) - set(branch))
        added = sorted(set(branch) - set(main))
        refused = bool(lost) or (single and not main_single) or any(
            branch.count(n) > 1 for n in branch) or any(
                n not in issued for n in added)
        return problem, refused, lost, (
            "seed %d: main %s%s, branch %s%s, issued %s" % (
                seed, main, " (one file)" if main_single else "",
                branch, " (one file)" if single else "", issued))

    def test_a_row_of_main_is_never_lost_and_the_rest_follows_the_rule(self):
        refusals = lands = 0
        for seed in self.SEEDS:
            with self.subTest(seed=seed):
                problem, refused, lost, why = self.problem(seed)
                self.assertEqual(problem is not None, refused,
                                 "%s: %s" % (why, problem))
                refusals += refused
                lands += not refused
                for n in lost:
                    self.assertRegex(problem, r"\bF%d\b" % n, why)
        # The draws must reach both answers, or the test proves nothing.
        self.assertGreater(refusals, 5)
        self.assertGreater(lands, 5)


if __name__ == "__main__":
    unittest.main()
