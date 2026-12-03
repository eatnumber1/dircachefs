# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for liveness_stall: a foreman is stalled when a step of it has a
MERGE verdict and is neither landing nor moving. The fixture is Floyd's and
Dijkstra's case: MERGE recorded, no run, no commit, not landed."""

import io
import json
import os
import tempfile
import unittest

from lane_fixture import commit, git, write
import liveness_stall
import review_verdict

REVIEWER = "dcfs-reviewer"
STYLE = "dcfs-style-reviewer"
MODEL = "claude-opus-5-5"


class Fixture(unittest.TestCase):
    """A main repository, two lane clones of it on step branches, a dashboard
    directory for the records, and a snapshot path."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = tmp.name
        self.main = os.path.join(self.root, "main")
        self.lanes = os.path.join(self.root, "lanes")
        self.dash = os.path.join(self.root, "dashboard")
        self.snapshot = os.path.join(self.root, "snapshot.json")
        os.makedirs(self.main)
        git(self.main, "init", "-q", "-b", "main")
        commit(self.main, "1.1: base", name="base", text="b\n")
        self.lane("5", "step-a")
        self.lane("6", "step-b")

    def lane(self, number, branch):
        path = os.path.join(self.lanes, "lane-" + number)
        os.makedirs(self.lanes, exist_ok=True)
        git(self.root, "clone", "-q", self.main, path)
        git(path, "checkout", "-q", "-b", branch)
        commit(path, "1.2: step " + branch, name=branch, text="s\n")
        return path

    def path(self, number):
        return os.path.join(self.lanes, "lane-" + number)

    def tip(self, number):
        return git(self.path(number), "rev-parse", "HEAD")

    def record(self, number, verdict="MERGE", role=REVIEWER, round_number=1):
        path = self.path(number)
        entry = review_verdict.make_entry(
            path, self.tip(number), MODEL, role, verdict, str(round_number),
            None, "2026-11-05T12:00:00Z")
        review_verdict.write_entry(self.dash, entry)

    def land(self, number):
        """What land does: main fast-forwards to the lane's tip."""
        git(self.main, "fetch", "-q", self.path(number), "HEAD")
        git(self.main, "merge", "-q", "--ff-only", "FETCH_HEAD")

    def check(self, roster, live=()):
        """One check: the report by name, with the snapshot kept on disk as
        the tool keeps it."""
        report = liveness_stall.check(
            roster, self.lanes, self.main, "main", self.dash, self.snapshot,
            {os.path.realpath(self.path(number)) for number in live})
        return {entry["name"]: entry for entry in report["foremen"]}

    FLOYD = [{"name": "Floyd", "lanes": ["5"]}]


class Classification(Fixture):

    def test_a_merge_recorded_idle_unlanded_step_is_stalled(self):
        self.record("5")

        floyd = self.check(self.FLOYD)["Floyd"]

        self.assertEqual(floyd["state"], "stalled")
        self.assertFalse(floyd["escalate"])
        self.assertEqual(floyd["stalled_count"], 1)
        self.assertIn("step-a", floyd["note"])

    def test_a_live_run_on_its_lane_is_moving(self):
        self.record("5")

        floyd = self.check(self.FLOYD, live={"5"})["Floyd"]

        self.assertEqual(floyd["state"], "moving")
        self.assertEqual(floyd["stalled_count"], 0)

    def test_a_new_commit_since_the_snapshot_is_moving(self):
        self.check(self.FLOYD)
        commit(self.path("5"), "1.2: more", name="more", text="m\n")
        self.record("5")

        floyd = self.check(self.FLOYD)["Floyd"]

        self.assertEqual(floyd["state"], "moving")
        self.assertIn("commit", floyd["note"])

    def test_a_landing_since_the_snapshot_is_moving(self):
        self.record("5")
        self.check(self.FLOYD)
        self.land("5")

        floyd = self.check(self.FLOYD)["Floyd"]

        self.assertEqual(floyd["state"], "moving")
        self.assertIn("landed", floyd["note"])

    def test_a_landed_step_alone_is_idle_not_stalled(self):
        self.record("5")
        self.land("5")
        self.check(self.FLOYD)

        floyd = self.check(self.FLOYD)["Floyd"]

        self.assertEqual(floyd["state"], "idle")

    def test_idle_without_a_merge_verdict_is_idle(self):
        floyd = self.check(self.FLOYD)["Floyd"]

        self.assertEqual(floyd["state"], "idle")
        self.assertEqual(floyd["stalled_count"], 0)

    def test_the_latest_round_decides(self):
        self.record("5", round_number=1)
        self.record("5", verdict="FIX", round_number=2)

        self.assertEqual(self.check(self.FLOYD)["Floyd"]["state"], "idle")

    def test_a_style_review_that_sends_it_back_is_not_a_merge(self):
        self.record("5")
        self.record("5", verdict="FIX", role=STYLE)

        self.assertEqual(self.check(self.FLOYD)["Floyd"]["state"], "idle")

    def test_a_merge_of_the_style_review_alone_is_not_a_merge(self):
        self.record("5", role=STYLE)

        self.assertEqual(self.check(self.FLOYD)["Floyd"]["state"], "idle")

    def test_a_foreman_is_moving_when_any_lane_moves(self):
        self.record("5")
        roster = [{"name": "Dijkstra", "lanes": ["5", "6"]}]

        dijkstra = self.check(roster, live={"6"})["Dijkstra"]

        self.assertEqual(dijkstra["state"], "moving")

    def test_a_foreman_is_stalled_when_one_of_its_lanes_is(self):
        self.record("5")
        roster = [{"name": "Dijkstra", "lanes": ["5", "6"]}]

        self.assertEqual(self.check(roster)["Dijkstra"]["state"], "stalled")

    def test_a_first_check_has_no_new_commit_to_show(self):
        self.record("5")

        self.assertFalse(os.path.exists(self.snapshot))
        self.assertEqual(self.check(self.FLOYD)["Floyd"]["state"], "stalled")

    def test_a_live_run_on_a_detached_lane_is_moving(self):
        git(self.path("5"), "checkout", "-q", "--detach")

        floyd = self.check(self.FLOYD, live={"5"})["Floyd"]

        self.assertEqual(floyd["state"], "moving")
        self.assertIn("live run", floyd["note"])

    def test_a_rewritten_tip_is_a_new_commit(self):
        self.check(self.FLOYD)
        git(self.path("5"), "commit", "-q", "--amend", "-m",
            "1.2: step again")
        self.record("5")

        floyd = self.check(self.FLOYD)["Floyd"]

        self.assertEqual(floyd["state"], "moving")
        self.assertIn("new commit", floyd["note"])

    def test_a_landed_step_stays_idle_after_main_moves_on(self):
        self.record("5")
        self.land("5")
        self.check(self.FLOYD)
        commit(self.main, "1.3: another landing", name="other", text="o\n")

        floyd = self.check(self.FLOYD)["Floyd"]

        self.assertEqual(floyd["state"], "idle")
        self.assertEqual(floyd["stalled_count"], 0)

    def test_a_landing_is_seen_after_main_moved_further(self):
        self.record("5")
        self.check(self.FLOYD)
        self.land("5")
        commit(self.main, "1.3: another landing", name="other", text="o\n")

        floyd = self.check(self.FLOYD)["Floyd"]

        self.assertEqual(floyd["state"], "moving")
        self.assertIn("landed", floyd["note"])

    def test_a_lane_that_is_missing_is_an_error(self):
        roster = [{"name": "Ghost", "lanes": ["99"]}]

        with self.assertRaises(liveness_stall.StallError) as ctx:
            self.check(roster)

        self.assertIn("lane-99", str(ctx.exception))

    def test_an_unreadable_record_is_an_error_not_an_idle(self):
        self.record("5")
        tree = git(self.path("5"), "rev-parse", "HEAD^{tree}")
        record = os.path.join(review_verdict.record_dir(self.dash, tree),
                              review_verdict.entry_name(REVIEWER, 1))
        write(record, "{ not json")

        with self.assertRaises(liveness_stall.StallError):
            self.check(self.FLOYD)


class Exemptions(Fixture):

    def test_an_interactive_foreman_is_exempt(self):
        self.record("5")
        roster = [{"name": "Brooks", "lanes": ["5"], "mode": "interactive"}]

        brooks = self.check(roster)["Brooks"]

        self.assertEqual(brooks["state"], "alive")
        self.assertFalse(brooks["escalate"])
        self.assertIn("interactive", brooks["note"])

    def test_a_paused_foreman_keeps_its_state(self):
        self.record("5")
        roster = [{"name": "Backus", "lanes": ["5"], "mode": "paused"}]

        self.assertEqual(self.check(roster)["Backus"]["state"], "paused")


class Escalation(Fixture):

    def test_stalled_at_two_consecutive_checks_escalates(self):
        self.record("5")

        first = self.check(self.FLOYD)["Floyd"]
        second = self.check(self.FLOYD)["Floyd"]

        self.assertFalse(first["escalate"])
        self.assertTrue(second["escalate"])
        self.assertEqual(second["stalled_count"], 2)

    def test_moving_between_two_stalled_checks_resets_the_count(self):
        self.record("5")
        self.check(self.FLOYD)
        self.check(self.FLOYD, live={"5"})

        third = self.check(self.FLOYD)["Floyd"]

        self.assertEqual(third["stalled_count"], 1)
        self.assertFalse(third["escalate"])

    def test_the_count_is_per_foreman(self):
        self.record("5")
        roster = self.FLOYD + [{"name": "Liskov", "lanes": ["6"]}]
        self.check(roster)

        report = self.check(roster)

        self.assertTrue(report["Floyd"]["escalate"])
        self.assertFalse(report["Liskov"]["escalate"])
        self.assertEqual(report["Liskov"]["stalled_count"], 0)

    def test_the_snapshot_keeps_the_tips_the_main_and_the_counts(self):
        self.record("5")
        self.check(self.FLOYD)

        with open(self.snapshot, encoding="utf-8") as f:
            saved = json.load(f)

        self.assertEqual(saved["main"], git(self.main, "rev-parse", "main"))
        self.assertEqual(saved["lanes"]["5"]["tip"], self.tip("5"))
        self.assertEqual(saved["foremen"]["Floyd"]["stalled_count"], 1)

    def test_a_snapshot_that_cannot_be_read_is_an_error(self):
        write(self.snapshot, "{ not json")

        with self.assertRaises(liveness_stall.StallError):
            self.check(self.FLOYD)


class LiveLanes(unittest.TestCase):
    """The lanes of running foreman commands, read from a fake /proc with the
    argv shapes of the real ones: foreman.py takes STEP LANE BRANCH
    PROMPT_FILE (a lane is a path), the C++ foreman `launch --lane=DIR`."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.proc = os.path.join(tmp.name, "proc")
        self.lanes = os.path.join(tmp.name, "lanes")
        for name in ("lane-1", "lane-14", "lane-9.gcl"):
            os.makedirs(os.path.join(self.lanes, name))
        self.next_pid = 100

    def process(self, *argv, cwd=None):
        self.next_pid += 1
        where = os.path.join(self.proc, str(self.next_pid))
        os.makedirs(where)
        write(os.path.join(where, "cmdline"), "\0".join(argv) + "\0")
        if cwd is not None:
            os.symlink(cwd, os.path.join(where, "cwd"))

    def lane(self, name):
        return os.path.realpath(os.path.join(self.lanes, name))

    def test_a_python_foreman_names_its_lane_as_the_second_positional(self):
        self.process("python3", "-I", "tools/agents/foreman.py", "25.94",
                     os.path.join(self.lanes, "lane-1"), "step-x", "p.md",
                     "--single", "--model", "m")

        self.assertEqual(liveness_stall.live_lanes(self.proc),
                         {self.lane("lane-1")})

    def test_lane_1_is_not_lane_14(self):
        self.process("python3", "foreman.py", "s", os.path.join(
            self.lanes, "lane-14"), "step-y", "p.md")

        self.assertNotIn(self.lane("lane-1"),
                         liveness_stall.live_lanes(self.proc))

    def test_a_read_only_run_names_its_directory(self):
        self.process("python3", "foreman.py", "s", os.path.join(
            self.lanes, "lane-9.gcl"), "p.md", "--single", "--read-only")

        self.assertEqual(liveness_stall.live_lanes(self.proc),
                         {self.lane("lane-9.gcl")})

    def test_the_cpp_foreman_takes_lane_equals_dir(self):
        self.process("/usr/bin/foreman", "launch",
                     "--lane=" + os.path.join(self.lanes, "lane-14"),
                     "--branch=step-z", "--step=1", "--runs=/r")

        self.assertEqual(liveness_stall.live_lanes(self.proc),
                         {self.lane("lane-14")})

    def test_the_cpp_foreman_takes_lane_dir_as_two_words(self):
        self.process("foreman", "launch", "--lane",
                     os.path.join(self.lanes, "lane-1"), "--step=1")

        self.assertEqual(liveness_stall.live_lanes(self.proc),
                         {self.lane("lane-1")})

    def test_a_relative_lane_is_read_against_the_process_cwd(self):
        self.process("python3", "foreman.py", "s", "lane-14", "step-y",
                     "p.md", cwd=self.lanes)

        self.assertEqual(liveness_stall.live_lanes(self.proc),
                         {self.lane("lane-14")})

    def test_other_commands_name_no_lane(self):
        self.process("python3", "-I", "tools/agents/foreman_session.py",
                     "s.json", "hi")
        self.process("vim", "--lane", "7", "foreman.txt")
        self.process("python3", "-I", "tools/agents/foreman_test.py")
        self.process("foreman", "wait", "--runs=/r", "run-1")

        self.assertEqual(liveness_stall.live_lanes(self.proc), set())

    def test_a_process_that_exits_while_read_is_skipped(self):
        os.makedirs(os.path.join(self.proc, "55"))
        os.makedirs(os.path.join(self.proc, "self"))

        self.assertEqual(liveness_stall.live_lanes(self.proc), set())


class Cli(Fixture):

    def setUp(self):
        super().setUp()
        self.no_processes = os.path.join(self.root, "noproc")
        os.makedirs(self.no_processes)

    def roster(self, entries):
        path = os.path.join(self.root, "roster.json")
        write(path, json.dumps(entries))
        return path

    def run_main(self, entries, proc=None):
        out = os.path.join(self.root, "stall.json")
        status = liveness_stall.main(
            ["--repo", self.main, "--lanes-dir", self.lanes, "--records",
             self.dash, "--snapshot", self.snapshot, "--roster",
             self.roster(entries), "--out", out, "--proc",
             proc or self.no_processes],
            stderr=io.StringIO())
        return status, out

    def test_it_writes_the_report_and_the_snapshot(self):
        self.record("5")

        status, out = self.run_main(self.FLOYD)

        self.assertEqual(status, 0)
        with open(out, encoding="utf-8") as f:
            report = json.load(f)
        self.assertEqual(report["foremen"][0]["state"], "stalled")
        self.assertTrue(os.path.exists(self.snapshot))
        self.assertIn("checked_at", report)

    def test_a_note_of_the_roster_is_not_carried(self):
        self.record("5")
        entries = [{"name": "Floyd", "lanes": ["5"], "state": "moving",
                    "note": "S1.2c landing, all well"}]

        _, out = self.run_main(entries)

        with open(out, encoding="utf-8") as f:
            text = f.read()
        self.assertNotIn("all well", text)
        self.assertNotIn('"moving"', text)

    def test_a_live_run_in_the_process_table_is_moving(self):
        self.record("5")
        proc = os.path.join(self.root, "proc")
        os.makedirs(os.path.join(proc, "7"))
        write(os.path.join(proc, "7", "cmdline"), "\0".join([
            "python3", "-I", "tools/agents/foreman.py", "1.2",
            self.path("5"), "step-a", "p.md"]) + "\0")

        _, out = self.run_main(self.FLOYD, proc=proc)

        with open(out, encoding="utf-8") as f:
            self.assertEqual(json.load(f)["foremen"][0]["state"], "moving")

    def test_an_unreadable_process_table_is_an_error(self):
        status, out = self.run_main(
            self.FLOYD, proc=os.path.join(self.root, "missing"))

        self.assertNotEqual(status, 0)
        self.assertFalse(os.path.exists(out))

    def test_an_error_is_a_nonzero_exit_and_no_report(self):
        status, out = self.run_main([{"name": "Ghost", "lanes": ["99"]}])

        self.assertNotEqual(status, 0)
        self.assertFalse(os.path.exists(out))
        self.assertFalse(os.path.exists(self.snapshot))


if __name__ == "__main__":
    unittest.main()
