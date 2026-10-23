# SPDX-License-Identifier: MIT
"""Tests for dashboard: the collectors, the state file and the text view.

Every test runs on temporary directories standing in for the dashboard
directory, the lane roots, /proc, the foreman runs and the main checkout, with
an injected clock and an injected command runner, as dashboard_lanes_test
does. Nothing reads the real home directory, runs git against the real
checkouts or calls a model.
"""

import datetime
import io
import json
import os
import subprocess
import tempfile
import unittest

import dashboard

TESTDATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "testdata")
UTC = datetime.timezone.utc
NOW = datetime.datetime(2026, 10, 23, 12, 0, tzinfo=UTC)
NOW_ISO = "2026-10-23T12:00:00Z"
HOUR = 3600
DAY = 86400


def read_fixture(name):
    with open(os.path.join(TESTDATA, name), encoding="utf-8") as f:
        return f.read()


def iso(seconds_before_now):
    when = NOW - datetime.timedelta(seconds=seconds_before_now)
    return when.strftime("%Y-%m-%dT%H:%M:%SZ")


def claude_panel(session, week, week_reset="Oct30,1am",
                 session_reset="6:20am"):
    """A Claude usage panel as foreman records it (spaces squeezed out)."""
    return (
        "Currentsession\n%d%%used\nResets%s(America/Los_Angeles)\n"
        "Currentweek(allmodels)\n%d%%used\nResets%s(America/Los_Angeles)\n"
        % (session, session_reset, week, week_reset)
    )


class Runner:
    """A fake command runner: the last rule whose words all occur wins."""

    def __init__(self):
        self.rules = []
        self.calls = []

    def on(self, words, stdout="", returncode=0, stderr=""):
        self.rules.append((tuple(words), stdout, returncode, stderr))

    def __call__(self, cmd, **kwargs):
        self.calls.append(list(cmd))
        for words, stdout, returncode, stderr in reversed(self.rules):
            if all(w in cmd for w in words):
                return subprocess.CompletedProcess(
                    cmd, returncode, stdout, stderr)
        return subprocess.CompletedProcess(
            cmd, 127, "", "no rule for %s" % " ".join(cmd))


def pool_toml(*pools, lane_roots=()):
    """TOML text for the given pools, each a dict of keys."""
    lines = []
    if lane_roots:
        lines.append("lane_roots = [%s]" % ", ".join(
            json.dumps(r) for r in lane_roots))
    for pool in pools:
        lines.append("[[pool]]")
        for key, value in pool.items():
            lines.append("%s = %s" % (key, json.dumps(value)))
    return "\n".join(lines) + "\n"


def weekly(name="Claude week", **extra):
    return dict(name=name, kind="weekly", meter="claude_usage",
                reading=name, target=95, **extra)


class Fixture(unittest.TestCase):
    """The temporary trees and the injected environment the tests share."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = tmp.name
        self.root = root
        self.dash = os.path.join(root, "dash")
        self.new_lanes = os.path.join(root, "lanes")
        self.old_lanes = os.path.join(root, "old-lanes")
        self.proc = os.path.join(root, "proc")
        self.runs = os.path.join(root, "foreman-runs")
        self.main_repo = os.path.join(root, "main")
        self.avail = os.path.join(root, "model_availability.json")
        self.pools_path = os.path.join(root, "pools.toml")
        for d in (self.dash, self.new_lanes, self.old_lanes, self.proc,
                  self.runs, os.path.join(self.main_repo, "docs", "plan",
                                          "phases")):
            os.makedirs(d)
        self.runner = Runner()
        self.stderr = io.StringIO()
        self.now = NOW_ISO
        self.write(self.pools_path, pool_toml(
            weekly(), lane_roots=[self.new_lanes, self.old_lanes]))

    @property
    def env(self):
        return dashboard.Env(
            dashboard_dir=self.dash,
            lanes_root=self.new_lanes,
            agents_dir="",
            proc_root=self.proc,
            main_repo=self.main_repo,
            now=lambda: self.now,
            stderr=self.stderr,
            runner=self.runner,
            lane_roots=[self.new_lanes, self.old_lanes],
            foreman_runs=self.runs,
            availability=self.avail,
            pools_path=self.pools_path,
        )

    def write(self, path, text, age=0):
        """Writes a file whose modification time is `age` seconds ago."""
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        when = NOW.timestamp() - age
        os.utime(path, (when, when))
        return path

    def make_lane(self, root, n, branch, dot_git_file=False):
        lane = os.path.join(root, "lane-%d" % n)
        os.makedirs(lane)
        head = "ref: refs/heads/%s\n" % branch
        if dot_git_file:
            gitdir = os.path.join(root, "gitdir-%d" % n)
            self.write(os.path.join(gitdir, "HEAD"), head)
            self.write(os.path.join(lane, ".git"), "gitdir: %s\n" % gitdir)
        else:
            self.write(os.path.join(lane, ".git", "HEAD"), head)
        return lane

    def git_answers(self, lane, ahead="0", status=""):
        self.runner.on(("-C", lane, "rev-list", "--count"), ahead)
        self.runner.on(("-C", lane, "status", "--porcelain"), status)

    def make_process(self, pid, argv, cwd=None, started_ticks=None):
        d = os.path.join(self.proc, str(pid))
        os.makedirs(d)
        with open(os.path.join(d, "cmdline"), "wb") as f:
            f.write(b"\0".join(a.encode() for a in argv) + b"\0")
        if cwd:
            os.symlink(cwd, os.path.join(d, "cwd"))
        if started_ticks is not None:
            fields = ["0"] * 18 + [str(started_ticks)] + ["0"] * 10
            self.write(os.path.join(d, "stat"),
                       "%d (python3) S %s\n" % (pid, " ".join(fields)))

    def boot_time(self, boot):
        self.write(os.path.join(self.proc, "stat"),
                   "cpu  1 2 3\nbtime %d\n" % boot.timestamp())

    def state(self):
        with open(os.path.join(self.dash, "state.json"),
                  encoding="utf-8") as f:
            return json.load(f)

    def pool(self, state, name):
        return {p["name"]: p for p in state["pools"]}[name]


class JudgePoolTest(unittest.TestCase):
    """The on-track arithmetic, on pure inputs."""

    def judge(self, pool, used, resets_in_days, history=(), mark=None,
              read_ago=60):
        reading = None
        if used is not None:
            reading = {
                "used_pct": used,
                "resets": (NOW + datetime.timedelta(days=resets_in_days)
                           ).strftime("%Y-%m-%dT%H:%M:%SZ"),
                "read_at": iso(read_ago),
            }
        return dashboard.judge_pool(pool, reading, list(history), mark, NOW)

    def test_weekly_under_pace_has_spare_to_place(self):
        # Halfway through the window (3.5 days left) at 40%: the pace is
        # 40 / 3.5 days, so the window ends at 80%, short of 95 - 10.
        got = self.judge(weekly(), 40, 3.5)
        self.assertEqual(got["status"], "under")
        self.assertAlmostEqual(got["projected"], 80, places=3)
        self.assertAlmostEqual(got["spare"], 15, places=3)

    def test_weekly_on_track_between_the_bounds(self):
        got = self.judge(weekly(), 45, 3.5)
        self.assertEqual(got["status"], "on track")
        self.assertAlmostEqual(got["need_per_day"], (95 - 45) / 3.5, places=3)

    def test_weekly_over_says_when_it_runs_dry(self):
        got = self.judge(weekly(), 60, 3.5)
        self.assertEqual(got["status"], "over")
        self.assertAlmostEqual(got["projected"], 120, places=3)
        pace = 60 / 3.5
        dry = NOW + datetime.timedelta(days=(100 - 60) / pace)
        self.assertEqual(got["dry_at"], dry.strftime("%Y-%m-%dT%H:%M:%SZ"))

    def test_weekly_pace_comes_from_the_last_day_of_readings(self):
        history = [{"when": iso(12 * HOUR), "used_pct": 44}]
        got = self.judge(weekly(), 45, 3.5, history=history, read_ago=0)
        # 1% in 12 hours is 2% a day: 45 + 2 * 3.5 = 52, far under 85.
        self.assertEqual(got["status"], "under")
        self.assertAlmostEqual(got["pace_per_day"], 2, places=3)

    def test_weekly_readings_older_than_a_day_do_not_set_the_pace(self):
        history = [{"when": iso(30 * HOUR), "used_pct": 0}]
        got = self.judge(weekly(), 45, 3.5, history=history)
        self.assertAlmostEqual(got["pace_per_day"], 45 / 3.5, places=3)

    def test_a_full_pool_is_exhausted_until_its_reset(self):
        got = self.judge(weekly(), 100, 3.5)
        self.assertEqual(got["status"], "exhausted")

    def test_a_reset_that_just_passed_is_not_judged(self):
        got = self.judge(weekly(), 80, -1 / 24)
        self.assertEqual(got["status"], "reset passed")

    def test_a_zero_length_window_is_not_judged(self):
        got = self.judge(weekly(window_days=0), 10, 3.5)
        self.assertEqual(got["status"], "no window")

    def test_no_reading_says_so(self):
        got = self.judge(weekly(), None, 3.5)
        self.assertEqual(got["status"], "no reading")

    def test_monthly_plan_that_cannot_reach_its_target_says_so(self):
        # One week left, 40% used, caps of 50% a week: at most 50 more points
        # can be spent, and 95 - 40 = 55 are needed.
        go = dict(name="Go", kind="monthly", meter="availability_mark",
                  mark="go", target=95, cap_5h=20, cap_week=50)
        got = self.judge(go, 40, 7)
        self.assertEqual(got["status"], "cannot finish")

    def test_monthly_plan_that_can_reach_its_target_is_judged_as_usual(self):
        go = dict(name="Go", kind="monthly", meter="availability_mark",
                  mark="go", target=95, cap_5h=20, cap_week=50)
        got = self.judge(go, 40, 14)
        self.assertNotEqual(got["status"], "cannot finish")
        self.assertEqual(got["status"], "under")

    def test_session_pool_is_available_until_full(self):
        pool = dict(name="Five-hour", kind="session", meter="agy",
                    reading="Five-hour")
        self.assertEqual(self.judge(pool, 44, 0.1)["status"], "available")
        self.assertEqual(self.judge(pool, 100, 0.1)["status"], "exhausted")
        self.assertEqual(self.judge(pool, 0, -1)["status"], "reset passed")

    def test_daily_free_tier_is_spent_while_its_mark_stands(self):
        pool = dict(name="Free", kind="daily", meter="availability_mark",
                    mark="opencode")
        mark = {"reason": "Free usage limit reached",
                "until": "2026-10-24T00:00:00Z"}
        got = dashboard.judge_pool(pool, None, [], mark, NOW)
        self.assertEqual(got["status"], "spent")
        self.assertIn("Free usage limit reached", got["note"])

    def test_daily_free_tier_unused_counts_the_hours_left(self):
        pool = dict(name="Free", kind="daily", meter="availability_mark",
                    mark="opencode")
        expired = {"reason": "old", "until": "2026-10-23T00:00:00Z"}
        for mark in (None, expired):
            got = dashboard.judge_pool(pool, None, [], mark, NOW)
            self.assertEqual(got["status"], "unused")
            self.assertEqual(got["resets"], "2026-10-24T00:00:00Z")
            self.assertIn("12.0 h", got["note"])

    def test_capped_plan_with_a_mark_is_paused(self):
        go = dict(name="Go", kind="monthly", meter="availability_mark",
                  mark="go", target=95)
        mark = {"reason": "5-hour window", "until": "2026-10-23T13:54:54Z"}
        got = dashboard.judge_pool(go, None, [], mark, NOW)
        self.assertEqual(got["status"], "paused")

    def test_capped_plan_without_a_cost_reading_is_unmetered(self):
        go = dict(name="Go", kind="monthly", meter="availability_mark",
                  mark="go", target=95)
        got = dashboard.judge_pool(go, None, [], None, NOW)
        self.assertEqual(got["status"], "unmetered")

    def test_unread_meters_are_unmetered_and_say_which_slice_reads_them(self):
        pool = dict(name="Credit", kind="monthly", meter="opencode_cost")
        got = dashboard.judge_pool(pool, None, [], None, NOW)
        self.assertEqual(got["status"], "unmetered")
        self.assertIn("25.94b", got["note"])


class LoadPoolsTest(Fixture):

    def test_the_example_config_loads(self):
        config = dashboard.load_pools(
            os.path.join(TESTDATA, "pools.example.toml"))
        names = [p["name"] for p in config["pools"]]
        self.assertIn("Claude week", names)
        self.assertIn("OpenCode Go", names)
        self.assertEqual(len(names), len(set(names)))
        self.assertEqual(len(config["lane_roots"]), 2)

    def test_lane_roots_expand_the_home_directory(self):
        self.write(self.pools_path, pool_toml(
            weekly(), lane_roots=["~/x/lanes"]))
        config = dashboard.load_pools(self.pools_path, home="/home/someone")
        self.assertEqual(config["lane_roots"], ["/home/someone/x/lanes"])

    def test_a_pool_needs_a_known_kind_and_meter(self):
        for bad in (dict(name="x", kind="hourly", meter="agy"),
                    dict(name="x", kind="weekly", meter="crystal ball"),
                    dict(kind="weekly", meter="agy")):
            self.write(self.pools_path, pool_toml(bad))
            with self.assertRaises(ValueError):
                dashboard.load_pools(self.pools_path)

    def test_pool_names_are_unique(self):
        self.write(self.pools_path, pool_toml(weekly(), weekly()))
        with self.assertRaises(ValueError):
            dashboard.load_pools(self.pools_path)

    def test_a_usage_meter_names_the_row_it_reads(self):
        self.write(self.pools_path, pool_toml(
            dict(name="x", kind="weekly", meter="claude_usage")))
        with self.assertRaises(ValueError):
            dashboard.load_pools(self.pools_path)

    def test_lane_roots_use_the_environments_home_directory(self):
        self.write(self.pools_path, pool_toml(
            weekly(), lane_roots=["~/x/lanes"]))
        env = self.env
        env.environ = {"HOME": "/home/someone"}
        self.assertEqual(dashboard.lane_roots(env), ["/home/someone/x/lanes"])

    def test_the_default_path_is_pools_toml_or_dcfs_pools(self):
        env = dashboard.Env.from_environ({"HOME": "/h"})
        self.assertEqual(env.pools_path, "/h/.config/dcfs/pools.toml")
        env = dashboard.Env.from_environ({"HOME": "/h", "DCFS_POOLS": "/p"})
        self.assertEqual(env.pools_path, "/p")


class CollectPoolsTest(Fixture):

    def test_the_newest_reading_wins(self):
        self.write(os.path.join(self.dash, "quota.json"), json.dumps([
            {"pool": "Claude week", "used_pct": 0,
             "resets": "2026-10-30T08:00:00Z"}]), age=30 * HOUR)
        self.write(os.path.join(self.runs, "b", "usage.after"),
                   claude_panel(1, 0), age=3 * HOUR)
        self.write(os.path.join(self.runs, "a", "usage.after"),
                   claude_panel(1, 1), age=1 * HOUR)
        pool = self.pool(dashboard.refresh(self.env), "Claude week")
        self.assertEqual(pool["used_pct"], 1)
        self.assertEqual(pool["read_at"], iso(HOUR))
        self.assertIn("a/usage.after", pool["source"])
        self.assertEqual(pool["resets"], "2026-10-30T08:00:00Z")

    def test_the_dashboards_own_quota_file_serves_when_nothing_is_newer(self):
        self.write(os.path.join(self.dash, "quota.json"), json.dumps([
            {"pool": "Claude week", "used_pct": 7,
             "resets": "2026-10-30T08:00:00Z"}]), age=2 * HOUR)
        pool = self.pool(dashboard.refresh(self.env), "Claude week")
        self.assertEqual(pool["used_pct"], 7)
        self.assertIn("quota.json", pool["source"])

    def test_a_reset_time_is_read_against_the_readings_clock(self):
        # Read at 02:00 Pacific, "6:20am" is that morning, 13:20Z. Read
        # against the later clock below it would be the next day's.
        self.now = "2026-10-23T21:00:00Z"
        self.write(self.pools_path, pool_toml(
            dict(name="Claude session", kind="session",
                 meter="claude_usage", reading="Claude session")))
        path = self.write(os.path.join(self.runs, "r", "usage.before"),
                          claude_panel(3, 1))
        read = datetime.datetime(2026, 10, 23, 9, tzinfo=UTC).timestamp()
        os.utime(path, (read, read))
        pool = self.pool(dashboard.refresh(self.env), "Claude session")
        self.assertEqual(pool["resets"], "2026-10-23T13:20:00Z")
        self.assertEqual(pool["status"], "reset passed")

    def test_the_recorded_foreman_panels_parse(self):
        self.write(os.path.join(self.runs, "25.93", "usage.before"),
                   read_fixture("foreman_usage_before.txt"), age=2 * HOUR)
        self.write(os.path.join(self.runs, "25.93", "usage.after"),
                   read_fixture("foreman_usage_after.txt"), age=HOUR)
        pool = self.pool(dashboard.refresh(self.env), "Claude week")
        self.assertEqual(pool["used_pct"], 0)
        self.assertEqual(pool["resets"], "2026-10-30T08:00:00Z")

    def test_a_falling_weekly_reading_is_refused(self):
        history = [{"pool": "Claude week", "when": iso(2 * HOUR),
                    "used_pct": 5, "resets": "2026-10-30T08:00:00Z"}]
        self.write(os.path.join(self.dash, "pools_history.json"),
                   json.dumps(history))
        self.write(os.path.join(self.runs, "a", "usage.after"),
                   claude_panel(1, 3), age=HOUR)
        state = dashboard.refresh(self.env)
        self.assertEqual(self.pool(state, "Claude week")["used_pct"], 5)
        self.assertTrue(any("refused" in e for e in state["errors"]),
                        state["errors"])
        with open(os.path.join(self.dash, "pools_history.json"),
                  encoding="utf-8") as f:
            self.assertEqual(json.load(f), history)

    def test_an_accepted_reading_joins_the_history_once(self):
        self.write(os.path.join(self.runs, "a", "usage.after"),
                   claude_panel(1, 4), age=HOUR)
        dashboard.refresh(self.env)
        dashboard.refresh(self.env)
        with open(os.path.join(self.dash, "pools_history.json"),
                  encoding="utf-8") as f:
            rows = json.load(f)
        self.assertEqual([(r["pool"], r["used_pct"]) for r in rows],
                         [("Claude week", 4)])

    def test_history_older_than_a_week_is_dropped(self):
        old = {"pool": "Claude week", "when": iso(8 * DAY), "used_pct": 90,
               "resets": "2026-10-22T08:00:00Z"}
        self.write(os.path.join(self.dash, "pools_history.json"),
                   json.dumps([old]))
        dashboard.refresh(self.env)
        with open(os.path.join(self.dash, "pools_history.json"),
                  encoding="utf-8") as f:
            self.assertEqual(json.load(f), [])

    def test_agy_panel_rows_fill_the_agy_pools(self):
        self.write(self.pools_path, pool_toml(
            dict(name="Gemini week", kind="weekly", meter="agy",
                 reading="Gemini week", target=95)))
        self.write(os.path.join(self.runs, "g", "usage.before"),
                   read_fixture("agy_usage.txt"), age=HOUR)
        pool = self.pool(dashboard.refresh(self.env), "Gemini week")
        self.assertEqual(pool["used_pct"], 58)
        self.assertEqual(pool["resets"], "2026-10-24T03:07:32Z")

    def test_marks_decide_the_free_tier_and_go(self):
        self.write(self.pools_path, pool_toml(
            dict(name="Free", kind="daily", meter="availability_mark",
                 mark="opencode"),
            dict(name="Go", kind="monthly", meter="availability_mark",
                 mark="opencode-go")))
        self.write(self.avail, json.dumps({"marks": {
            "opencode": {"reason": "Free usage limit reached",
                         "until": "2026-10-24T00:00:00Z"},
            "opencode-go": {"reason": "Go usage limit exceeded",
                            "until": "2026-10-23T13:54:54Z"}}}), age=HOUR)
        state = dashboard.refresh(self.env)
        self.assertEqual(self.pool(state, "Free")["status"], "spent")
        self.assertEqual(self.pool(state, "Go")["status"], "paused")

    def test_no_reading_anywhere_leaves_the_pool_unread(self):
        pool = self.pool(dashboard.refresh(self.env), "Claude week")
        self.assertEqual(pool["status"], "no reading")
        self.assertIsNone(pool["used_pct"])

    def test_read_meters_reads_them_in_the_foreground(self):
        self.runner.on(("tools/agents/claude_usage.py",), claude_panel(2, 9))
        self.runner.on(("agy", "-p", "/usage"), read_fixture("agy_usage.txt"))
        state = dashboard.refresh(self.env, read_meters=True)
        pool = self.pool(state, "Claude week")
        self.assertEqual(pool["used_pct"], 9)
        self.assertEqual(pool["read_at"], NOW_ISO)
        self.assertIn("live", pool["source"])

    def test_a_meter_that_fails_is_reported_and_the_old_reading_serves(self):
        self.write(os.path.join(self.dash, "quota.json"), json.dumps([
            {"pool": "Claude week", "used_pct": 7,
             "resets": "2026-10-30T08:00:00Z"}]), age=2 * HOUR)
        self.runner.on(("tools/agents/claude_usage.py",), "", returncode=1,
                       stderr="usage panel not found")
        self.runner.on(("agy", "-p", "/usage"), "", returncode=1,
                       stderr="not logged in")
        state = dashboard.refresh(self.env, read_meters=True)
        self.assertEqual(self.pool(state, "Claude week")["used_pct"], 7)
        self.assertTrue(any("usage panel not found" in e
                            for e in state["errors"]), state["errors"])


class ForemanArgvTest(unittest.TestCase):

    def test_the_recorded_single_claude_run(self):
        argv = ("python3 -I tools/agents/foreman.py 25.94 "
                "/home/russ/Sources/dircachefs/lanes/lane-5 step-25.94a "
                "/home/russ/.cache/dcfs/foreman-prompts/25.94a.md --single "
                "--backend claude --model sonnet --effort high --parent "
                "25.94 --min-weekly-pct 10 --out "
                "/home/russ/.cache/dcfs/foreman-runs/25.94a").split()
        got = dashboard.parse_foreman_argv(argv)
        self.assertEqual(got["step"], "25.94")
        self.assertEqual(got["lane"],
                         "/home/russ/Sources/dircachefs/lanes/lane-5")
        self.assertEqual(got["branch"], "step-25.94a")
        self.assertEqual(got["mode"], "single")
        self.assertEqual(got["backend"], "claude")
        self.assertEqual(got["model"], "sonnet")
        self.assertEqual(got["effort"], "high")
        self.assertEqual(got["out"],
                         "/home/russ/.cache/dcfs/foreman-runs/25.94a")

    def test_orchestrator_mode_and_equals_flags(self):
        argv = ["python3", "foreman.py", "25.33", "/l/lane-2", "step-25.33",
                "/p.md", "--model=gemini-3.8-flash-medium", "--out=/o"]
        got = dashboard.parse_foreman_argv(argv)
        self.assertEqual(got["mode"], "orchestrator")
        self.assertEqual(got["model"], "gemini-3.8-flash-medium")
        self.assertEqual(got["out"], "/o")

    def test_read_only_runs_have_no_branch(self):
        argv = ["python3", "foreman.py", "25.89", "/l/lane-4", "/p.md",
                "--single", "--read-only"]
        got = dashboard.parse_foreman_argv(argv)
        self.assertEqual(got["mode"], "read-only")
        self.assertEqual(got["lane"], "/l/lane-4")
        self.assertEqual(got["branch"], "")

    def test_other_programs_are_not_foreman(self):
        self.assertIsNone(dashboard.parse_foreman_argv(
            ["vim", "tools/agents/foreman.py"]))
        self.assertIsNone(dashboard.parse_foreman_argv(
            ["python3", "-I", "tools/agents/foreman_test.py"]))


class CollectLanesTest(Fixture):

    def lane_setup(self):
        self.boot_time(NOW - datetime.timedelta(days=3))
        self.runner.on(("rev-parse", "main"), "0873c3ef\n")
        lane1 = self.make_lane(self.old_lanes, 1, "step-25.9b",
                               dot_git_file=True)
        lane2 = self.make_lane(self.old_lanes, 2, "main", dot_git_file=True)
        lane3 = self.make_lane(self.new_lanes, 3, "step-25.94a")
        lane4 = self.make_lane(self.new_lanes, 4, "main")
        for lane in (lane1, lane2, lane3, lane4):
            self.git_answers(lane)
        return lane1, lane2, lane3, lane4

    def test_both_lane_roots_are_read(self):
        self.lane_setup()
        got = dashboard.refresh(self.env)["lanes"]
        self.assertEqual([r["lane"] for r in got],
                         ["lane-1", "lane-2", "lane-3", "lane-4"])
        self.assertEqual([r["branch"] for r in got],
                         ["step-25.9b", "main", "step-25.94a", "main"])
        self.assertEqual([r["step"] for r in got],
                         ["25.9b", "main", "25.94a", "main"])

    def test_a_lane_that_is_not_a_checkout_is_listed_empty(self):
        os.makedirs(os.path.join(self.new_lanes, "lane-7"))
        row = dashboard.refresh(self.env)["lanes"][0]
        self.assertEqual((row["lane"], row["branch"], row["state"]),
                         ("lane-7", "", "idle"))

    def test_a_foreman_process_is_a_worker_of_its_lane(self):
        _, _, lane3, _ = self.lane_setup()
        out = os.path.join(self.runs, "25.94a")
        self.write(os.path.join(out, "worker.jsonl"), "{}", age=5 * 60)
        argv = ["python3", "-I", "tools/agents/foreman.py", "25.94", lane3,
                "step-25.94a", "/p.md", "--single", "--backend", "claude",
                "--model", "sonnet", "--effort", "high", "--out", out]
        self.make_process(4242, argv, started_ticks=int(
            (3 * DAY - 2 * HOUR) * os.sysconf("SC_CLK_TCK")))
        rows = {r["lane"]: r for r in dashboard.refresh(self.env)["lanes"]}
        row = rows["lane-3"]
        self.assertEqual(row["state"], "working")
        [worker] = [w for w in row["workers"] if w["kind"] == "foreman"]
        self.assertEqual(worker["pid"], 4242)
        self.assertEqual(worker["backend"], "claude")
        self.assertEqual(worker["model"], "sonnet")
        self.assertEqual(worker["effort"], "high")
        self.assertEqual(worker["mode"], "single")
        self.assertEqual(worker["started"], iso(2 * HOUR))
        self.assertEqual(worker["last_activity"], iso(5 * 60))
        self.assertEqual(worker["out_dir"], out)
        self.assertEqual(rows["lane-4"]["workers"], [])

    def test_a_foreman_in_the_old_lane_root_is_found(self):
        lane1, _, _, _ = self.lane_setup()
        argv = ["python3", "-I", "tools/agents/foreman.py", "26.46", lane1,
                "step-26.46-r3", "/p.md", "--single", "--out",
                os.path.join(self.runs, "26.46-r3")]
        self.make_process(77, argv, started_ticks=0)
        rows = {r["lane"]: r for r in dashboard.refresh(self.env)["lanes"]}
        self.assertEqual([w["kind"] for w in rows["lane-1"]["workers"]],
                         ["foreman"])

    def test_an_agy_process_is_a_worker_of_the_lane_it_runs_in(self):
        lane1, _, _, _ = self.lane_setup()
        self.make_process(88, ["/usr/bin/agy", "--model",
                               "gemini-3.8-flash-high", "--mode", "plan"],
                          cwd=lane1)
        rows = {r["lane"]: r for r in dashboard.refresh(self.env)["lanes"]}
        [worker] = rows["lane-1"]["workers"]
        self.assertEqual(worker["kind"], "agy")
        self.assertEqual(worker["model"], "gemini-3.8-flash")
        self.assertEqual(worker["effort"], "high")
        self.assertIn("read-only", worker["label"])
        self.assertEqual(rows["lane-1"]["state"], "working")

    def test_opencode_subagents_in_a_lane_are_listed_not_counted_as_busy(self):
        lane1, _, lane3, _ = self.lane_setup()
        text = read_fixture("opencode_sessions.json")
        text = text.replace("@LANE3@", lane3).replace("@LANE1@", lane1)
        self.runner.on(("opencode", "api", "get", "/api/session"), text)
        rows = {r["lane"]: r for r in dashboard.refresh(self.env)["lanes"]}
        [worker] = rows["lane-3"]["workers"]
        self.assertEqual(worker["kind"], "opencode")
        self.assertEqual(worker["agent"], "dcfs-mechanical")
        self.assertEqual(worker["provider"], "yubaba")
        self.assertEqual(worker["model"], "qwen3.8-27b")
        self.assertEqual(worker["updated"], iso(5 * 60))
        self.assertEqual(rows["lane-3"]["state"], "idle")
        self.assertEqual([w["agent"] for w in rows["lane-1"]["workers"]],
                         ["dcfs-style-reviewer"])

    def test_a_session_without_a_parent_or_outside_the_lanes_is_not_listed(
            self):
        lane1, _, lane3, _ = self.lane_setup()
        text = read_fixture("opencode_sessions.json")
        text = text.replace("@LANE3@", lane3).replace("@LANE1@", lane1)
        self.runner.on(("opencode", "api", "get", "/api/session"), text)
        listed = [w for r in dashboard.refresh(self.env)["lanes"]
                  for w in r["workers"]]
        self.assertNotIn("nvidia", [w["provider"] for w in listed])

    def test_a_branch_ahead_of_main_with_no_worker_awaits_review(self):
        _, _, lane3, _ = self.lane_setup()
        self.git_answers(lane3, ahead="3\n", status=" M tools/x.py\n")
        rows = {r["lane"]: r for r in dashboard.refresh(self.env)["lanes"]}
        self.assertEqual(rows["lane-3"]["state"],
                         "awaiting review or merge")
        self.assertEqual(rows["lane-3"]["ahead"], 3)
        self.assertTrue(rows["lane-3"]["dirty"])
        self.assertEqual(rows["lane-4"]["state"], "idle")
        self.assertFalse(rows["lane-4"]["dirty"])

    def test_a_failing_git_leaves_ahead_and_dirty_unknown(self):
        _, _, lane3, _ = self.lane_setup()
        self.runner.on(("-C", lane3, "rev-list", "--count"), "",
                       returncode=128, stderr="bad object")
        self.runner.on(("-C", lane3, "status", "--porcelain"), "",
                       returncode=128, stderr="not a repo")
        rows = {r["lane"]: r for r in dashboard.refresh(self.env)["lanes"]}
        self.assertIsNone(rows["lane-3"]["ahead"])
        self.assertIsNone(rows["lane-3"]["dirty"])


class CollectForemenTest(Fixture):

    def test_running_done_and_dead_runs(self):
        self.boot_time(NOW - datetime.timedelta(days=1))
        lane = self.make_lane(self.new_lanes, 5, "step-25.94a")
        self.git_answers(lane)
        self.runner.on(("rev-parse", "main"), "0873c3ef\n")
        live = os.path.join(self.runs, "25.94a")
        self.write(os.path.join(live, "worker.jsonl"), "{}", age=60)
        self.make_process(10, ["python3", "-I", "foreman.py", "25.94", lane,
                               "step-25.94a", "/p.md", "--single", "--out",
                               live], started_ticks=0)
        done = os.path.join(self.runs, "25.93")
        self.write(os.path.join(done, "summary.md"), "# 25.93\n\nbranch\n",
                   age=2 * HOUR)
        self.write(os.path.join(done, "tokens.json"), json.dumps({
            "sessions": [{"duration_s": 1711.9}],
            "total": {"cost_usd": 2.8178}}), age=2 * HOUR)
        self.write(os.path.join(done, "usage.before"),
                   read_fixture("foreman_usage_before.txt"), age=3 * HOUR)
        self.write(os.path.join(done, "usage.after"),
                   read_fixture("foreman_usage_after.txt"), age=2 * HOUR)
        dead = os.path.join(self.runs, "25.93-r3")
        self.write(os.path.join(dead, "worker.jsonl"), "{}", age=3 * HOUR)
        runs = {r["run"]: r for r in dashboard.refresh(self.env)["foremen"]}
        self.assertEqual(runs["25.94a"]["state"], "running")
        self.assertEqual(runs["25.94a"]["pid"], 10)
        self.assertEqual(runs["25.93"]["state"], "done")
        self.assertEqual(runs["25.93"]["step"], "25.93")
        self.assertAlmostEqual(runs["25.93"]["cost_usd"], 2.8178)
        self.assertAlmostEqual(runs["25.93"]["duration_s"], 1711.9)
        self.assertEqual(runs["25.93"]["week_before"], 0)
        self.assertEqual(runs["25.93"]["week_after"], 0)
        self.assertEqual(runs["25.93-r3"]["state"], "dead")

    def test_runs_idle_for_more_than_a_day_are_not_listed(self):
        self.write(os.path.join(self.runs, "old", "summary.md"), "# 1.1\n",
                   age=2 * DAY)
        self.write(os.path.join(self.runs, "older", "worker.jsonl"), "{}",
                   age=9 * DAY)
        self.assertEqual(dashboard.refresh(self.env)["foremen"], [])

    def test_a_log_file_next_to_a_run_is_not_a_run(self):
        self.write(os.path.join(self.runs, "25.94a.log"), "", age=60)
        self.assertEqual(dashboard.refresh(self.env)["foremen"], [])


class QuestionsTest(unittest.TestCase):

    HEADER = "id\tdate\tkind\ttext\tprovisional\tstatus\n"

    def test_a_header_alone_has_no_rows(self):
        self.assertEqual(dashboard.parse_questions(self.HEADER), [])

    def test_rows_are_parsed(self):
        text = (self.HEADER
                + "q1\t2026-10-23\tquestion\tShip the page?\tyes\topen\n"
                + "q2\t2026-10-22\tapproval\tBusybox blob\t\tapproved\n")
        rows = dashboard.parse_questions(text)
        self.assertEqual([r["id"] for r in rows], ["q1", "q2"])
        self.assertEqual(rows[0]["provisional"], "yes")
        self.assertEqual(rows[1]["status"], "approved")

    def test_the_header_must_match(self):
        with self.assertRaises(ValueError):
            dashboard.parse_questions("id\tdate\ttext\n")
        with self.assertRaises(ValueError):
            dashboard.parse_questions("")

    def test_a_short_or_long_row_names_its_line(self):
        for row in ("q1\t2026-10-23\tquestion\ttext\topen\n",
                    "q1\t2026-10-23\tquestion\ttext\t\topen\textra\n"):
            with self.assertRaisesRegex(ValueError, "line 2"):
                dashboard.parse_questions(self.HEADER + row)

    def test_an_unknown_kind_is_refused(self):
        with self.assertRaisesRegex(ValueError, "kind"):
            dashboard.parse_questions(
                self.HEADER + "q1\t2026-10-23\tgossip\tt\t\topen\n")

    def test_blank_lines_are_skipped(self):
        rows = dashboard.parse_questions(
            self.HEADER + "\nq1\t2026-10-23\treview\tt\t\topen\n\n")
        self.assertEqual(len(rows), 1)


class CollectWaitingTest(Fixture):

    def test_open_questions_and_branches_awaiting_review(self):
        self.write(os.path.join(self.main_repo, "docs", "plan",
                                "questions.tsv"),
                   QuestionsTest.HEADER
                   + "q1\t2026-10-22\tquestion\tShip the page?\tyes\topen\n"
                   + "q2\t2026-10-21\tapproval\tBlob\t\tapproved\n")
        self.runner.on(("rev-parse", "main"), "0873c3ef\n")
        lane = self.make_lane(self.new_lanes, 3, "step-25.94a")
        self.git_answers(lane, ahead="2\n")
        waiting = dashboard.refresh(self.env)["waiting"]
        self.assertEqual([(w["kind"], w["id"]) for w in waiting],
                         [("question", "q1"), ("review", "lane-3")])
        self.assertEqual(waiting[0]["provisional"], "yes")
        self.assertEqual(waiting[0]["since"], "2026-10-22")
        self.assertIn("step-25.94a", waiting[1]["text"])

    def test_a_missing_questions_file_is_reported_not_guessed(self):
        state = dashboard.refresh(self.env)
        self.assertEqual(state["waiting"], [])
        self.assertTrue(any(e.startswith("waiting:") for e in state["errors"]),
                        state["errors"])


class MainFindingsCiTest(Fixture):

    def test_main_ahead_of_origin(self):
        self.runner.on(("rev-list", "--count", "origin/main..main"), "68\n")
        self.assertEqual(dashboard.refresh(self.env)["main"],
                         {"ahead_of_origin": 68})

    def test_ci_comes_from_the_ci_reader_file(self):
        runs = [{"run": "1", "workflow": "ci", "commit": "abcd1234",
                 "result": "success", "trigger": "push",
                 "started": "2026-10-23T10:00:00Z"}]
        self.write(os.path.join(self.dash, "ci.json"), json.dumps(runs),
                   age=2 * HOUR)
        ci = dashboard.refresh(self.env)["ci"]
        self.assertEqual(ci["runs"], runs)
        self.assertEqual(ci["read_at"], iso(2 * HOUR))

    def test_open_findings_are_counted_by_severity(self):
        header = ("date\tstep\tround\treviewer\tseverity\tcategory\trule\t"
                  "file\tsummary\tmechanizable\toutcome\n")
        rows = [
            "2026-10-17\t25.34\t1\tr\tblocker\tc\t-\tf\ts\tno\tfixed\n",
            "2026-10-18\t25.35\t1\tr\tshould\tc\t-\tf\ts\tno\t\n",
            "2026-10-18\t25.35\t1\tr\tshould\tc\t-\tf\ts\tno\t\n",
            "2026-10-18\t25.36\t1\tr\tnit\tc\t-\tf\ts\tno\t\n",
            "2026-10-18\t25.36\t1\tr\tnone\tclean\t-\tf\ts\tno\t\n",
        ]
        self.write(os.path.join(self.main_repo, "docs", "plan",
                                "review-findings.tsv"), header + "".join(rows))
        findings = dashboard.refresh(self.env)["findings"]
        self.assertEqual(findings["open"], 3)
        self.assertEqual(findings["by_severity"], {"should": 2, "nit": 1})

    def test_findings_with_the_wrong_header_are_refused(self):
        self.write(os.path.join(self.main_repo, "docs", "plan",
                                "review-findings.tsv"), "a\tb\n")
        state = dashboard.refresh(self.env)
        self.assertTrue(any(e.startswith("findings:")
                            for e in state["errors"]), state["errors"])


class MilestonesTest(unittest.TestCase):

    TABLE = (
        "| | Milestone | Steps | Done when |\n"
        "|---|---|---|---|\n"
        "| M0 | Gates | 5.18 (done 2026-10-19, 37c2990a..9957121c), 25.48 "
        "and 25.49 items 2-4 (done 2026-10-19), 25.63, 25.68 (25.68a merged "
        "2026-10-20, 1764c63f), 25.81 (after the Fri 2026-10-23 reset, "
        "after 25.79; clerk batch 59) | diff coverage runs |\n"
        "| M1 | Gaps proved | 25.28b, 17.2e (done), then in this order: "
        "12.16a, 25.10a/b/c | every promise has a test |\n"
    )

    def parse(self, table=None):
        return dashboard.parse_milestones(
            "## Milestones (russ)\n\n" + (table or self.TABLE) + "\ntext\n")

    def test_entries_split_at_top_level_commas_only(self):
        rows = {r["id"]: r for r in self.parse()["rows"]}
        self.assertEqual(rows["M0"]["total"], 5)
        self.assertEqual(rows["M1"]["total"], 4)

    def test_an_entry_is_done_when_its_parentheses_say_done(self):
        rows = {r["id"]: r for r in self.parse()["rows"]}
        self.assertEqual(rows["M0"]["done"], 2)
        self.assertEqual(rows["M1"]["done"], 1)
        done = [e["text"] for e in rows["M0"]["entries"] if e["done"]]
        self.assertTrue(done[0].startswith("5.18"))
        self.assertTrue(done[1].startswith("25.48 and 25.49"))

    def test_the_gate_text_and_name_are_kept(self):
        rows = {r["id"]: r for r in self.parse()["rows"]}
        self.assertEqual(rows["M0"]["gate"], "diff coverage runs")
        self.assertEqual(rows["M1"]["name"], "Gaps proved")

    def test_a_lead_in_phrase_is_not_part_of_an_entry(self):
        rows = {r["id"]: r for r in self.parse()["rows"]}
        texts = [e["text"] for e in rows["M1"]["entries"]]
        self.assertEqual(texts, ["25.28b", "17.2e (done)", "12.16a",
                                 "25.10a/b/c"])

    def test_merged_but_not_done_is_counted_open_and_said(self):
        notes = self.parse()["notes"]
        self.assertTrue(any("merged" in n and "1" in n for n in notes), notes)

    def test_the_counting_rule_is_stated(self):
        notes = self.parse()["notes"]
        self.assertTrue(any("comma" in n for n in notes), notes)

    def test_a_row_that_is_not_four_cells_is_reported(self):
        got = self.parse("| M9 | Odd | only three |\n")
        self.assertEqual(got["rows"], [])
        self.assertTrue(any("M9" in n for n in got["notes"]), got["notes"])

    def test_a_readme_without_the_table_says_so(self):
        got = dashboard.parse_milestones("# nothing here\n")
        self.assertEqual(got["rows"], [])
        self.assertTrue(got["notes"])

    def test_the_recorded_readme_excerpt(self):
        got = dashboard.parse_milestones(read_fixture("plan_readme_excerpt.md"))
        self.assertEqual([r["id"] for r in got["rows"]],
                         ["M0", "M1", "M2", "M2.5", "M3", "M4", "M5"])
        for row in got["rows"]:
            self.assertGreater(row["total"], 0, row["id"])
            self.assertTrue(row["gate"], row["id"])
        m0 = got["rows"][0]
        self.assertGreater(m0["done"], 5)
        self.assertLess(m0["done"], m0["total"])


class QueueTest(unittest.TestCase):

    TEXT = (
        "## Queue (russ)\n\n"
        "Intro prose.\n\n"
        "M0, gates (about a week, lane T):\n\n"
        "0. 5.18 virtio-scsi: done 2026-10-19 (37c2990a..9957121c).\n"
        "2c1. 25.59 `plan.json` in `DATASETS`: the step-order dataset never\n"
        "    reached the dashboard. After 25.54's position; none. Queued.\n"
        "3. 25.50 done 2026-10-19 (cef83075..626595ad); none.\n"
        "11e-1. 25.68b rule anchors: after 25.68a. Queued.\n"
        "\n"
        "M1 block 1, prove the gaps (lane P unless marked):\n"
        "\n"
        "13. 12.16a rename slice a1: the atomicity proof comes first.\n"
        "14. 25.10a retry loops out: not started. Not started.\n"
        "\n## Open decisions\n\n"
        "99. not a queue item\n"
    )

    def items(self):
        return {i["id"]: i for i in dashboard.parse_queue(self.TEXT)["items"]}

    def test_items_include_indented_continuations(self):
        items = self.items()
        self.assertEqual(list(items), ["0", "2c1", "3", "11e-1", "13", "14"])
        self.assertIn("reached the dashboard", items["2c1"]["text"])

    def test_the_status_word_decides_the_state(self):
        items = self.items()
        self.assertEqual(items["0"]["state"], "done")
        self.assertEqual(items["2c1"]["state"], "queued")
        self.assertEqual(items["3"]["state"], "done")
        self.assertEqual(items["11e-1"]["state"], "queued")
        self.assertEqual(items["13"]["state"], "unmarked")
        self.assertEqual(items["14"]["state"], "queued")

    def test_an_item_remembers_its_block(self):
        items = self.items()
        self.assertEqual(items["0"]["group"], "M0")
        self.assertEqual(items["13"]["group"], "M1")

    def test_items_after_the_queue_section_are_not_read(self):
        self.assertNotIn("99", self.items())

    def test_unmarked_items_are_reported_in_the_notes(self):
        notes = dashboard.parse_queue(self.TEXT)["notes"]
        self.assertTrue(any("1 of 6" in n and "unmarked" in n for n in notes),
                        notes)

    def test_the_recorded_readme_excerpt(self):
        got = dashboard.parse_queue(read_fixture("plan_readme_excerpt.md"))
        ids = [i["id"] for i in got["items"]]
        self.assertEqual(ids[0], "0")
        self.assertIn("2c1", ids)
        self.assertEqual(len(ids), len(set(ids)))
        states = {i["id"]: i["state"] for i in got["items"]}
        self.assertEqual(states["0"], "done")
        self.assertEqual(states["2c1"], "queued")


class PlanHeadingsTest(Fixture):

    def phases(self, root):
        return os.path.join(root, "docs", "plan", "phases")

    def test_a_step_finds_its_heading_or_its_parents(self):
        self.write(os.path.join(self.phases(self.main_repo), "25.md"),
                   "# Phase 25\n\n## 25.94 Mission Control (russ)\n\n"
                   "## 25.9b Finish it\n\n### 25.95 not a step heading\n")
        headings = dashboard.plan_headings(self.phases(self.main_repo))
        self.assertEqual(dashboard.heading_for("25.94a", headings),
                         "25.94 Mission Control (russ)")
        self.assertEqual(dashboard.heading_for("25.94", headings),
                         "25.94 Mission Control (russ)")
        self.assertEqual(dashboard.heading_for("25.9b", headings),
                         "25.9b Finish it")
        self.assertEqual(dashboard.heading_for("26.46-r3", headings), "")
        self.assertEqual(dashboard.heading_for("main", headings), "")
        self.assertEqual(dashboard.heading_for("25.95", headings), "")

    def test_working_lists_each_lane_step_with_its_heading(self):
        self.runner.on(("rev-parse", "main"), "0873c3ef\n")
        lane3 = self.make_lane(self.new_lanes, 3, "step-25.94a")
        lane4 = self.make_lane(self.new_lanes, 4, "step-26.46-r3")
        lane5 = self.make_lane(self.new_lanes, 5, "step-99.9")
        self.make_lane(self.new_lanes, 6, "main")
        for lane in (lane3, lane4, lane5):
            self.git_answers(lane, ahead="1\n")
        self.write(os.path.join(self.phases(lane3), "25.md"),
                   "## 25.94 Mission Control (russ)\n")
        self.write(os.path.join(self.phases(self.main_repo), "26.md"),
                   "## 26.46 CI triage (russ)\n")
        self.make_process(5, ["python3", "foreman.py", "26.46", lane4,
                              "step-26.46-r3", "/p.md", "--single", "--out",
                              os.path.join(self.runs, "x")],
                          started_ticks=0)
        self.boot_time(NOW - datetime.timedelta(days=1))
        working = {w["lane"]: w for w in dashboard.refresh(self.env)["working"]}
        self.assertEqual(sorted(working), ["lane-3", "lane-4", "lane-5"])
        self.assertEqual(working["lane-3"]["heading"],
                         "25.94 Mission Control (russ)")
        self.assertEqual(working["lane-4"]["heading"], "26.46 CI triage (russ)")
        self.assertEqual(working["lane-4"]["state"], "working")
        self.assertEqual(working["lane-5"]["heading"], "")


class LandedTest(Fixture):

    LOG = (
        "aaaa1111\t2026-10-22T20:00:00-07:00\t25.93: foreman: kill sessions\n"
        "bbbb2222\t2026-10-22T19:00:00-07:00\t25.93: foreman_test: compaction\n"
        "cccc3333\t2026-10-22T18:00:00-07:00\tplan: clerk batch 62\n"
        "dddd4444\t2026-10-21T10:00:00-07:00\t26.46-r3: umount helper\n"
        "eeee5555\t2026-10-20T10:00:00-07:00\tMerge branch 'x'\n"
    )

    def test_first_parent_merges_are_grouped_by_step(self):
        self.runner.on(("log", "--first-parent", "main"), self.LOG)
        landed = dashboard.refresh(self.env)["landed"]
        self.assertEqual(landed["since"], iso(7 * DAY))
        self.assertEqual([g["step"] for g in landed["groups"]],
                         ["25.93", "26.46-r3"])
        first = landed["groups"][0]
        self.assertEqual([c["hash"] for c in first["commits"]],
                         ["aaaa1111", "bbbb2222"])
        self.assertEqual(first["commits"][0]["subject"],
                         "25.93: foreman: kill sessions")
        self.assertEqual(first["newest"], "2026-10-22T20:00:00-07:00")

    def test_bookkeeping_commits_are_counted_not_listed(self):
        self.runner.on(("log", "--first-parent", "main"), self.LOG)
        landed = dashboard.refresh(self.env)["landed"]
        self.assertEqual(landed["bookkeeping"], {"plan": 1, "other": 1})

    def test_the_log_is_asked_for_the_last_seven_days(self):
        self.runner.on(("log", "--first-parent", "main"), "")
        dashboard.refresh(self.env)
        [call] = [c for c in self.runner.calls if "--first-parent" in c]
        self.assertIn("--since=" + iso(7 * DAY), call)
        landed = dashboard.refresh(self.env)["landed"]
        self.assertEqual((landed["groups"], landed["bookkeeping"]), ([], {}))

    def test_a_real_git_log_has_the_format_the_parser_reads(self):
        repo = self.main_repo
        env = {"PATH": os.environ["PATH"], "HOME": self.root,
               "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@x",
               "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@x",
               "GIT_CONFIG_GLOBAL": "/dev/null",
               "GIT_CONFIG_SYSTEM": "/dev/null"}
        subprocess.run(["git", "init", "-q", "-b", "main"], cwd=repo,
                       check=True, env=env)
        # The older commit first: git log --since stops at the first commit
        # older than the date.
        for n, when in enumerate(("2026-10-10T20:00:00Z",
                                  "2026-10-22T20:00:00Z")):
            commit_env = dict(env, GIT_COMMITTER_DATE=when,
                              GIT_AUTHOR_DATE=when)
            subprocess.run(["git", "commit", "-q", "--allow-empty", "-m",
                            "25.%d: thing" % (91 - n)], cwd=repo,
                           check=True, env=commit_env)
        e = self.env
        e.runner = subprocess.run
        landed = dashboard.collect_landed(e, {})
        self.assertEqual([g["step"] for g in landed["groups"]], ["25.90"])


class NextTest(Fixture):

    def test_next_lists_open_milestone_entries_and_queued_items(self):
        readme = read_fixture("plan_readme_excerpt.md")
        self.write(os.path.join(self.main_repo, "docs", "plan", "README.md"),
                   readme)
        got = dashboard.refresh(self.env)["next"]
        self.assertEqual(got["milestone"], "M0")
        self.assertTrue(got["entries"])
        self.assertFalse(any("(done" in e for e in got["entries"]))
        self.assertTrue(got["queue"])
        self.assertTrue(all(q["state"] != "done" for q in got["queue"]))
        self.assertLessEqual(len(got["entries"]), dashboard.NEXT_SHOWN)
        self.assertLessEqual(len(got["queue"]), dashboard.NEXT_SHOWN)

    def test_milestone_progress_comes_with_the_gate(self):
        self.write(os.path.join(self.main_repo, "docs", "plan", "README.md"),
                   read_fixture("plan_readme_excerpt.md"))
        got = dashboard.refresh(self.env)["milestones"]
        self.assertEqual(got["rows"][0]["id"], "M0")
        self.assertIn("done", got["rows"][0])
        self.assertIn("gate", got["rows"][0])
        self.assertTrue(got["notes"])

    def test_a_missing_readme_is_an_error_not_a_guess(self):
        state = dashboard.refresh(self.env)
        self.assertTrue(any(e.startswith("milestones:")
                            for e in state["errors"]), state["errors"])
        self.assertEqual(state["milestones"], {"rows": [], "notes": []})


class RefreshTest(Fixture):

    def test_the_state_file_has_every_section(self):
        state = dashboard.refresh(self.env)
        self.assertEqual(state, self.state())
        self.assertEqual(state["generated"], NOW_ISO)
        for key in ("errors", "stale", "pools", "lanes", "foremen", "waiting",
                    "main", "ci", "findings", "working", "next", "landed",
                    "milestones", "pending"):
            self.assertIn(key, state)

    def test_a_failed_collector_keeps_its_old_section_and_adds_an_error(self):
        self.write(os.path.join(self.runs, "a", "usage.after"),
                   claude_panel(1, 4), age=HOUR)
        first = dashboard.refresh(self.env)
        self.write(self.pools_path, "this is [not toml")
        second = dashboard.refresh(self.env)
        self.assertEqual(second["pools"], first["pools"])
        self.assertIn("pools", second["stale"])
        self.assertTrue(any(e.startswith("pools:") for e in second["errors"]))
        self.assertNotIn("pools", first["stale"])

    def test_a_failed_collector_with_no_old_section_is_empty(self):
        self.write(self.pools_path, "this is [not toml")
        state = dashboard.refresh(self.env)
        self.assertEqual(state["pools"], [])
        self.assertIn("pools", state["stale"])

    def test_other_sections_survive_one_failure(self):
        self.write(self.pools_path, "this is [not toml")
        self.runner.on(("rev-list", "--count", "origin/main..main"), "5\n")
        state = dashboard.refresh(self.env)
        self.assertEqual(state["main"], {"ahead_of_origin": 5})

    def test_a_section_that_recovers_is_no_longer_stale(self):
        self.write(self.pools_path, "this is [not toml")
        dashboard.refresh(self.env)
        self.write(self.pools_path, pool_toml(weekly()))
        self.assertNotIn("pools", dashboard.refresh(self.env)["stale"])

    def test_pending_names_what_slice_b_adds(self):
        pending = dashboard.refresh(self.env)["pending"]
        for name in ("servers", "paid credit", "ledger anomalies", "chains"):
            self.assertIn(name, pending)

    def test_nothing_is_retried(self):
        self.write(self.pools_path, "this is [not toml")
        self.runner.on(("rev-list", "--count"), "", returncode=1,
                       stderr="boom")
        dashboard.refresh(self.env)
        rev_lists = [c for c in self.runner.calls
                     if c[:1] == ["git"] and "origin/main..main" in c]
        self.assertEqual(len(rev_lists), 1)


def sample_state():
    return {
        "generated": NOW_ISO,
        "errors": ["lanes: boom"],
        "stale": ["lanes"],
        "pending": ["servers", "paid credit"],
        "pools": [
            {"name": "Claude week", "kind": "weekly", "status": "under",
             "used_pct": 40, "resets": "2026-10-30T08:00:00Z",
             "window_start": "2026-10-23T08:00:00Z", "read_at": iso(600),
             "projected": 80.0, "spare": 15.0, "need_per_day": 8.0,
             "target": 95, "note": "", "source": "foreman 25.93"},
            {"name": "OpenCode free tier", "kind": "daily",
             "status": "spent", "used_pct": None,
             "resets": "2026-10-24T00:00:00Z", "window_start": None,
             "read_at": iso(HOUR), "projected": None, "note": "limit",
             "source": "marks"},
        ],
        "lanes": [
            {"lane": "lane-3", "path": "/l/lane-3", "branch": "step-25.94a",
             "step": "25.94a", "ahead": 2, "dirty": True, "state": "working",
             "workers": [{"kind": "foreman", "pid": 1, "step": "25.94",
                          "backend": "claude", "model": "sonnet",
                          "effort": "high", "mode": "single",
                          "started": iso(2 * HOUR),
                          "last_activity": iso(120), "out_dir": "/o"}]},
            {"lane": "lane-4", "path": "/l/lane-4", "branch": "main",
             "step": "main", "ahead": 0, "dirty": False, "state": "idle",
             "workers": []},
        ],
        "foremen": [
            {"run": "25.93", "state": "done", "step": "25.93", "pid": None,
             "cost_usd": 2.8178, "duration_s": 1711.9, "week_before": 0,
             "week_after": 0, "last_activity": iso(2 * HOUR)}],
        "waiting": [{"kind": "question", "id": "q1",
                     "text": "Ship the page?", "provisional": "yes",
                     "since": "2026-10-22", "where": "questions.tsv"}],
        "main": {"ahead_of_origin": 68},
        "ci": {"read_at": iso(HOUR), "runs": [
            {"run": "1", "workflow": "ci", "commit": "abcd1234",
             "result": "success", "trigger": "push",
             "started": "2026-10-23T10:00:00Z"}]},
        "findings": {"open": 3, "by_severity": {"should": 2, "nit": 1}},
        "working": [
            {"lane": "lane-3", "step": "25.94a",
             "heading": "25.94 Mission Control (russ)", "state": "working",
             "workers": ["foreman claude/sonnet"], "ahead": 2},
            {"lane": "lane-5", "step": "99.9", "heading": "",
             "state": "awaiting review or merge", "workers": [], "ahead": 1}],
        "next": {"milestone": "M0",
                 "entries": ["25.63", "25.81 (after the reset)"],
                 "queue": [{"id": "2c1", "text": "25.59 plan.json",
                            "state": "queued"}],
                 "notes": ["queue statuses are free text"]},
        "landed": {"since": iso(7 * DAY), "groups": [
            {"step": "25.93", "newest": "2026-10-22T20:00:00-07:00",
             "commits": [{"hash": "aaaa1111",
                          "date": "2026-10-22T20:00:00-07:00",
                          "subject": "25.93: foreman: kill sessions"}]}],
            "bookkeeping": {"plan": 195, "other": 3}},
        "milestones": {"rows": [
            {"id": "M0", "name": "Gates", "done": 12, "total": 40,
             "gate": "diff coverage runs", "entries": []}],
            "notes": ["counted by comma-separated entry"]},
    }


class RenderTest(unittest.TestCase):

    def text(self, state=None):
        return dashboard.render_text(state or sample_state(), UTC)

    def test_both_views_are_present_under_their_names(self):
        text = self.text()
        self.assertIn("OPS", text)
        self.assertIn("PRODUCT", text)
        self.assertLess(text.index("OPS"), text.index("PRODUCT"))

    def test_ops_panels(self):
        text = self.text()
        for panel in ("Pools", "Waiting on russ", "Lanes", "Foremen",
                      "Merged", "Findings"):
            self.assertIn(panel, text)
        self.assertIn("Claude week", text)
        self.assertIn("under", text)
        self.assertIn("lane-3", text)
        self.assertIn("Ship the page?", text)
        self.assertIn("68", text)

    def test_product_panels(self):
        text = self.text()
        self.assertIn("Being worked on", text)
        self.assertIn("25.94 Mission Control (russ)", text)
        self.assertIn("(no plan heading)", text)
        self.assertIn("Next", text)
        self.assertIn("25.81", text)
        self.assertIn("Landed in the last 7 days", text)
        self.assertIn("25.93: foreman: kill sessions", text)
        self.assertIn("Milestones", text)
        self.assertIn("12/40", text)
        self.assertIn("diff coverage runs", text)

    def test_bookkeeping_commits_are_one_line(self):
        text = self.text()
        self.assertIn("195 plan, 3 other commits not listed", text)

    def test_a_long_group_shows_its_newest_commits_and_a_count(self):
        state = sample_state()
        group = state["landed"]["groups"][0]
        group["commits"] = [
            {"hash": "h%d" % n, "date": group["newest"],
             "subject": "25.93: change %d" % n} for n in range(6)]
        text = self.text(state)
        self.assertIn("25.93: change 2", text)
        self.assertNotIn("25.93: change 3", text)
        self.assertIn("(+3 more)", text)

    def test_many_steps_are_cut_to_a_screenful(self):
        state = sample_state()
        state["landed"]["groups"] = [
            {"step": "26.%d" % n, "newest": "2026-10-22T20:00:00-07:00",
             "commits": [{"hash": "h", "date": "2026-10-22T20:00:00-07:00",
                          "subject": "26.%d: x" % n}]}
            for n in range(15)]
        text = self.text(state)
        self.assertIn("26.11: x", text)
        self.assertNotIn("26.12: x", text)
        self.assertIn("(+3 more steps)", text)

    def test_a_lane_that_cannot_count_its_commits_says_so(self):
        state = sample_state()
        state["lanes"][1].update(branch="step-1.1", ahead=None,
                                 state="unknown")
        self.assertRegex(self.text(state), r"lane-4 .*unknown.*ahead \?")

    def test_reading_ages_are_shown(self):
        self.assertIn("read 10 min ago", self.text())

    def test_stale_sections_and_errors_are_flagged(self):
        text = self.text()
        self.assertIn("lanes: boom", text)
        self.assertRegex(text, r"Lanes.*stale")

    def test_unreliable_fields_say_so_in_the_panel(self):
        text = self.text()
        self.assertIn("queue statuses are free text", text)
        self.assertIn("counted by comma-separated entry", text)

    def test_not_yet_collected_panels_are_named(self):
        self.assertIn("servers, paid credit", self.text())

    def test_times_are_in_the_given_zone(self):
        pacific = datetime.timezone(datetime.timedelta(hours=-7), "PDT")
        text = dashboard.render_text(sample_state(), pacific)
        self.assertIn("01:00", text)
        self.assertIn("PDT", text)

    def test_an_empty_state_still_renders(self):
        text = dashboard.render_text(
            {"generated": NOW_ISO, "errors": [], "stale": [], "pools": []},
            UTC)
        self.assertIn("OPS", text)
        self.assertIn("PRODUCT", text)


class MainTest(Fixture):

    def run_main(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = dashboard.main(list(argv), stdout=out, stderr=err,
                              env=self.env)
        return code, out.getvalue(), err.getvalue()

    def test_show_before_any_refresh_says_to_refresh(self):
        code, out, err = self.run_main("show")
        self.assertEqual(code, 1)
        self.assertIn("refresh", err)
        self.assertEqual(out, "")

    def test_refresh_writes_the_state_and_show_prints_both_views(self):
        code, out, _ = self.run_main("refresh")
        self.assertEqual((code, out), (0, ""))
        self.assertEqual(self.state()["generated"], NOW_ISO)
        code, out, _ = self.run_main("show")
        self.assertEqual(code, 0)
        self.assertIn("OPS", out)
        self.assertIn("PRODUCT", out)

    def test_refresh_reports_errors_on_stderr_and_still_succeeds(self):
        self.write(self.pools_path, "this is [not toml")
        code, out, err = self.run_main("refresh")
        self.assertEqual(code, 0)
        self.assertIn("pools:", err)

    def test_refresh_takes_the_lock_of_dashboard_lanes(self):
        self.run_main("refresh")
        self.assertTrue(os.path.exists(os.path.join(self.dash, "lock")))

    def test_an_unwritable_state_directory_fails(self):
        blocker = os.path.join(self.root, "blocker")
        self.write(blocker, "")
        env = self.env
        env.dashboard_dir = os.path.join(blocker, "dash")
        out, err = io.StringIO(), io.StringIO()
        code = dashboard.main(["refresh"], stdout=out, stderr=err, env=env)
        self.assertEqual(code, 1)
        self.assertIn("dashboard", err.getvalue())

    def test_a_command_line_error_returns_two(self):
        code, _, _ = self.run_main("bogus")
        self.assertEqual(code, 2)


if __name__ == "__main__":
    unittest.main()
