# SPDX-License-Identifier: MIT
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
            set(live))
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

    def test_lanes_of_running_foreman_commands(self):
        ps = "\n".join([
            "python3 -I tools/agents/foreman.py --lane 5 --model x job.md",
            "python3 -I foreman.py --lane=9.gcl run",
            "python3 -I tools/agents/foreman_session.py s.json hi",
            "vim --lane 7 foreman.txt",
            "python3 -I tools/agents/foreman.py --lane-sandbox off"])

        self.assertEqual(liveness_stall.live_lanes(ps), {"5", "9.gcl"})


class Cli(Fixture):

    def roster(self, entries):
        path = os.path.join(self.root, "roster.json")
        write(path, json.dumps(entries))
        return path

    def run_main(self, entries, ps=""):
        out = os.path.join(self.root, "stall.json")
        status = liveness_stall.main(
            ["--repo", self.main, "--lanes-dir", self.lanes, "--records",
             self.dash, "--snapshot", self.snapshot, "--roster",
             self.roster(entries), "--out", out],
            ps_text=ps, stderr=io.StringIO())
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

    def test_a_live_run_in_the_process_list_is_moving(self):
        self.record("5")

        _, out = self.run_main(
            self.FLOYD, ps="python3 foreman.py --lane 5 --model m")

        with open(out, encoding="utf-8") as f:
            self.assertEqual(json.load(f)["foremen"][0]["state"], "moving")

    def test_an_error_is_a_nonzero_exit_and_no_report(self):
        status, out = self.run_main([{"name": "Ghost", "lanes": ["99"]}])

        self.assertNotEqual(status, 0)
        self.assertFalse(os.path.exists(out))
        self.assertFalse(os.path.exists(self.snapshot))


if __name__ == "__main__":
    unittest.main()
