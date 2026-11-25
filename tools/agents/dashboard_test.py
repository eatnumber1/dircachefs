# SPDX-License-Identifier: MIT
"""Tests for dashboard: the collectors, the state file and the text view.

Every test runs on temporary directories standing in for the dashboard
directory, the lane roots, /proc, the foreman runs and the main checkout, with
an injected clock and an injected command runner, as dashboard_lanes_test
does. Nothing reads the real home directory, runs git against the real
checkouts or calls a model.
"""

import dataclasses
import datetime
import errno
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import dashboard
import dashboard_base as base
import followups
import foreman
import model_chain
import opencode_go
import review_findings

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


ALTERNATES = "GIT_ALTERNATE_OBJECT_DIRECTORIES"
HEAD_OF_LANE = "a" * 40


class Runner:
    """A fake command runner: the last rule whose words all occur wins."""

    def __init__(self):
        self.rules = []
        self.calls = []
        self.kwargs = []

    def on(self, words, stdout="", returncode=0, stderr=""):
        self.rules.append((tuple(words), stdout, returncode, stderr))

    def __call__(self, cmd, **kwargs):
        self.calls.append(list(cmd))
        self.kwargs.append(kwargs)
        for words, stdout, returncode, stderr in reversed(self.rules):
            if all(w in cmd for w in words):
                return subprocess.CompletedProcess(
                    cmd, returncode, stdout, stderr)
        return subprocess.CompletedProcess(
            cmd, 127, "", "no rule for %s" % " ".join(cmd))


def pool_toml(*pools, lane_roots=(), tools=None):
    """TOML text for the given pools, each a dict of keys.

    `tools` is the top-level tool paths, {"opencode": "/path"}.
    """
    lines = ["%s = %s" % (k, json.dumps(v)) for k, v in (tools or {}).items()]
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


def rate_limit(age, five, seven):
    """A session's rate_limit record, as foreman writes it to tokens.json."""
    return {"read_at": iso(age), "status": "allowed", "windows": {
        "five_hour": {"utilization": five, "resets_at": 1792790400},
        "seven_day": {"utilization": seven, "resets_at": 1793347200}}}


def credit(**extra):
    """The paid credit: a ceiling over one period, read from the stats."""
    pool = dict(name="Anthropic credit", kind="credit", meter="opencode_cost",
                provider="anthropic", ceiling_usd=195,
                period_start="2026-10-07T00:00:00Z",
                period_end="2026-11-07T00:00:00Z")
    pool.update(extra)
    return pool


def deepseek_pool(**extra):
    """The DeepSeek prepaid balance, read from its own endpoint."""
    pool = dict(name="DeepSeek credit", kind="credit",
                meter="deepseek_balance", provider="deepseek")
    pool.update(extra)
    return pool


def ms(iso_time):
    when = datetime.datetime.fromisoformat(iso_time.replace("Z", "+00:00"))
    return int(when.timestamp() * 1000)


def stats(models, since="2026-10-22T02:52:25Z"):
    """OpenCode's session stats: models is [(provider, model, cost)]."""
    return json.dumps({"data": {
        "range": {"from": ms(since), "to": ms(NOW_ISO)},
        "cost": sum(m[2] for m in models),
        "models": [{"model": {"id": m[1], "providerID": m[0],
                              "variant": "high"}, "cost": m[2], "steps": 1}
                   for m in models]}})


STATS_CMD = ("opencode", "api", "get", "/api/experimental/session/stats")


def session(provider, created_ago, updated_ago, outcome=None, parent=None,
            sid=None, **extra):
    row = {"id": sid or "ses_%s_%d" % (provider, created_ago),
           "projectID": "prj", "cost": 0, "tokens": {},
           "model": {"id": "m", "providerID": provider, "variant": "default"},
           "time": {"created": ms(iso(created_ago)),
                    "updated": ms(iso(updated_ago))},
           "location": {"directory": "/tmp"}}
    if outcome:
        row["outcome"] = outcome
    if parent:
        row["parentID"] = parent
    row.update(extra)
    return row


LEDGER_COLUMNS = [
    "id", "dispatched", "step", "task_class", "agent", "model", "effort",
    "tokens", "duration_s", "rounds", "blockers", "shoulds", "nits",
    "escapes", "verdict", "notes", "input_tokens", "output_tokens",
    "cache_read_tokens", "cache_creation_tokens"]


def ledger_text(*rows):
    """A dispatch ledger: each row a dict of columns; the rest are empty."""
    lines = ["\t".join(LEDGER_COLUMNS)]
    for row in rows:
        lines.append("\t".join(str(row.get(c, "")) for c in LEDGER_COLUMNS))
    return "\n".join(lines) + "\n"


FINDINGS_HEADER = ("date\tstep\tround\treviewer\tseverity\tcategory\trule\t"
                   "file\tsummary\tmechanizable\toutcome\n")


def finding(step, reviewer, severity, outcome):
    return "\t".join(["2026-10-20", step, "1", reviewer, severity, "c", "-",
                      "f", "s", "no", outcome]) + "\n"


class Fixture(unittest.TestCase):
    """The temporary trees and the injected environment the tests share."""

    def setUp(self):
        network = mock.patch.object(dashboard.openrouter_meter, 'fetch')
        fetch = network.start()
        self.addCleanup(network.stop)
        self.addCleanup(fetch.assert_not_called)
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = tmp.name
        self.root = root
        seed = os.path.join(root, "seed.toml")
        self.write(seed, "")
        # Keep synthetic routing independent of the milestone seed snapshot.
        patch = mock.patch.object(model_chain, "config_seed",
                                  return_value=seed)
        patch.start()
        self.addCleanup(patch.stop)
        self.dash = os.path.join(root, "dash")
        self.new_lanes = os.path.join(root, "lanes")
        self.old_lanes = os.path.join(root, "old-lanes")
        self.proc = os.path.join(root, "proc")
        self.runs = os.path.join(root, "foreman-runs")
        self.main_repo = os.path.join(root, "main")
        self.avail = os.path.join(root, "model_availability.json")
        self.pools_path = os.path.join(root, "pools.toml")
        self.chains_path = os.path.join(root, "model_chains.toml")
        self.trial_draft = os.path.join(root, "dec-scores-draft.md")
        for d in (self.dash, self.new_lanes, self.old_lanes, self.proc,
                  self.runs, os.path.join(self.main_repo, "docs", "plan",
                                          "phases")):
            os.makedirs(d)
        self.runner = Runner()
        self.stderr = io.StringIO()
        self.now = NOW_ISO
        # The OpenCode Go meter reader; None would read the
        # real one, so only a test of the default sets it so.
        self.go_meter = None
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
            chains=self.chains_path,
            trial_draft=self.trial_draft,
            go_meter=self.go_meter,
            environ={'HOME': self.root},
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

    def git_answers(self, lane, ahead="0", status="",
                    branch_subjects="25.94a: unmerged work\n",
                    main_subjects="25.93: older step\n"):
        # Main's git reads the lane's objects (an alternate object
        # directory) to count the lane's commits and list their subjects
        # against main's: nothing is fetched into, or written in, main.
        head = HEAD_OF_LANE
        self.runner.on(("-C", lane, "rev-parse", "HEAD"), head + "\n")
        self.runner.on(("-C", lane, "rev-parse", "--git-path", "objects"),
                       os.path.join(lane, ".git", "objects") + "\n")
        self.runner.on(("-C", self.main_repo, "rev-list", "--count",
                        "main.." + head), ahead)
        self.runner.on(("-C", self.main_repo, "log", "--format=%s",
                        "main.." + head), branch_subjects)
        self.runner.on(("-C", self.main_repo, "log", "--format=%s", "main"),
                       main_subjects)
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

    def plan_file(self, name, text):
        return self.write(
            os.path.join(self.main_repo, "docs", "plan", name), text)

    def plan_findings(self, text):
        """docs/plan/review-findings/ holds the rows of `text` (a header,
        then rows), one file per review (F854), and no other."""
        path = os.path.join(self.main_repo, "docs", "plan",
                            "review-findings")
        shutil.rmtree(path, ignore_errors=True)
        os.makedirs(path)
        review_findings.write_split(
            self.main_repo, review_findings.split_ledger(
                text.splitlines()[1:]))

    def plan_rows(self, text):
        """docs/plan/followups/ holds the rows of `text` (a header, then
        rows), one file per row named by its id (F853), and no other."""
        path = os.path.join(self.main_repo, "docs", "plan", "followups")
        shutil.rmtree(path, ignore_errors=True)
        for line in text.split("\n")[1:]:
            if line:
                self.write(os.path.join(path, line.split("\t")[0] + ".tsv"),
                           line + "\n")

    def ledger_file(self, text):
        """Writes the dispatch ledger, kept in the dashboard directory."""
        return self.write(os.path.join(self.dash, "dispatch_ledger.tsv"), text)

    def opencode_sessions(self, *sessions):
        self.runner.on(("opencode", "api", "get", "/api/session"),
                       json.dumps({"data": list(sessions)}))


class OpenrouterDashboardTest(Fixture):

    def test_balance_daily_and_jobs_at_measured_mix(self):
        env = dataclasses.replace(self.env, openrouter_meter=lambda: {
            'balance': 90, 'usage_daily': 2,
            'balance_source': 'account credits'})
        with mock.patch.object(dashboard, 'read_ledger', return_value=[
            {'notes': 'requested=openrouter/test/model; cost_usd=2; '
             'cost_source=openrouter balance delta',
             'dispatched': NOW_ISO}]*2):
            section = dashboard.collect_openrouter(env, {'errors': []})
        self.assertEqual(section['jobs_left'], 40)
        self.assertEqual(section['usage_daily'], 2)
        state = {'openrouter': section}
        self.assertIn('$90.00', dashboard.openrouter_line(state))
        self.assertIn('40', dashboard.openrouter_line(state))

    def test_no_reading_and_no_mix_are_explicit(self):
        self.ledger_file(ledger_text())
        section = dashboard.collect_openrouter(self.env, {'errors': []})
        self.assertIn('no reading', dashboard.openrouter_line(
            {'openrouter': section}))
        env = dataclasses.replace(self.env, openrouter_meter=lambda: {
            'balance': 9, 'usage_daily': 0, 'balance_source': 'key limit'})
        with mock.patch.object(dashboard, 'read_ledger', return_value=[]):
            section = dashboard.collect_openrouter(env, {'errors': []})
        self.assertIsNone(section['jobs_left'])

    def test_normal_refresh_uses_latest_foreman_provider_snapshot(self):
        self.ledger_file(ledger_text())
        self.write(os.path.join(self.runs, 'job', 'openrouter.json'),
            json.dumps(dict(balance=90, usage_daily=2,
                            balance_source='account credits', read_at=NOW_ISO)))
        section = dashboard.collect_openrouter(self.env, {'errors': []})
        self.assertEqual(section['balance'], 90)
        self.assertEqual(section['read_at'], NOW_ISO)

    def test_failed_live_read_does_not_show_old_balance(self):
        self.ledger_file(ledger_text())
        self.write(self.env.path('state.json'), json.dumps({'openrouter': {
            'balance': 100, 'read_at': NOW_ISO}}))
        def broken():
            raise dashboard.openrouter_meter.OpenrouterMeterError('HTTP 403')
        state = {'errors': []}
        section = dashboard.collect_openrouter(dataclasses.replace(
            self.env, openrouter_meter=broken), state)
        self.assertNotIn('balance', section)
        self.assertIn('HTTP 403', state['errors'][0])

    def test_balance_less_snapshot_preserves_last_good_reading(self):
        self.ledger_file(ledger_text())
        status = dict(balance=90, usage_daily=2,
                      balance_source='account credits', read_at=iso(HOUR))
        self.write(os.path.join(self.runs, 'good', 'openrouter.json'),
                   json.dumps(status))
        self.write(os.path.join(self.runs, 'failed', 'openrouter.json'),
                   json.dumps(dict(read_at=NOW_ISO)))
        section = dashboard.collect_openrouter(self.env, {'errors': []})
        self.assertEqual(section['balance'], 90)
        self.assertEqual(section['read_at'], iso(HOUR))
        self.write(self.env.path('state.json'),
                   json.dumps({'openrouter': status}))
        section = dashboard.collect_openrouter(self.env, {'errors': []})
        self.assertEqual(section['balance'], 90)
        self.assertEqual(section['read_at'], iso(HOUR))

    def test_unexpected_reader_error_never_echoes_secret(self):
        self.ledger_file(ledger_text())
        def broken():
            raise ValueError('SECRET')
        state = {'errors': []}
        section = dashboard.collect_openrouter(dataclasses.replace(
            self.env, openrouter_meter=broken), state)
        self.assertNotIn('balance', section)
        self.assertNotIn('SECRET', str(state))

    def test_runway_excludes_unknown_negative_and_older_costs(self):
        status = dict(balance=90, usage_daily=2,
                      balance_source='account credits', read_at=NOW_ISO)
        self.write(self.env.path('state.json'),
                   json.dumps({'openrouter': status}))
        self.write(os.path.join(self.runs, 'old', 'openrouter.json'),
                   json.dumps(dict(status, balance=100, read_at=iso(HOUR))))
        self.write(os.path.join(self.runs, 'empty', 'tokens.json'), '{}')
        cost_note = 'cost_source=openrouter balance delta; cost_usd='
        rows = [dict(notes=cost_note + c, dispatched=when) for c, when in (
                         ('2', NOW_ISO), ('0', NOW_ISO), ('-1', NOW_ISO),
                         ('unknown', NOW_ISO), ('3', iso(DAY)))]
        with mock.patch.object(dashboard, 'read_ledger', return_value=rows):
            section = dashboard.collect_openrouter(self.env, {'errors': []})
        self.assertEqual(section['balance'], 90)
        self.assertEqual(section['mix_jobs'], 2)
        self.assertEqual(section['jobs_left'], 80)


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

    def test_a_credit_pool_without_a_reading_says_so(self):
        got = dashboard.judge_pool(credit(), None, [], None, NOW)
        self.assertEqual(got["status"], "no reading")

    def test_a_metered_daily_pool_without_a_reading_says_so(self):
        # Nothing read the Workers AI day, so nothing says it is unused.
        got = dashboard.judge_pool(workers_ai(), None, [], None, NOW)
        self.assertEqual(got["status"], "no reading")

    def test_a_marked_metered_daily_pool_is_paused(self):
        # A mark pauses the Workers AI day as it pauses any metered pool.
        mark = {"until": None, "reason": "out of neurons"}
        got = dashboard.judge_pool(workers_ai(), None, [], mark, NOW)
        self.assertEqual((got["status"], got["note"]),
                         ("paused", "out of neurons, until cleared"))


class PoolOverlayTest(unittest.TestCase):

    def test_missing_local_pools_use_the_seed_with_empty_home(self):
        with tempfile.TemporaryDirectory() as home:
            env = dashboard.Env.from_environ({"HOME": home})
            config = dashboard.load_pools(env.pools_path, home)
            self.assertIn("Claude week", [p["name"] for p in config["pools"]])
            self.assertEqual(config["lane_roots"],
                             [home + "/Sources/dircachefs/lanes"])

    def test_dcfs_pools_overrides_one_key_and_keeps_seed_pools(self):
        with tempfile.TemporaryDirectory() as home:
            path = os.path.join(home, "overlay.toml")
            with open(path, "w", encoding="utf-8") as f:
                f.write('lane_roots = ["~/other/lanes"]\n')
            env = dashboard.Env.from_environ({"HOME": home,
                                              "DCFS_POOLS": path})
            config = dashboard.load_pools(env.pools_path, home)
            self.assertEqual(config["lane_roots"], [home + "/other/lanes"])
            self.assertIn("Claude week", [p["name"] for p in config["pools"]])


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

    def test_no_reading_is_a_reason_in_words(self):
        for bad in (1, True, "", ["agy"]):
            self.write(self.pools_path, pool_toml(free_tier(no_reading=bad)))
            with self.assertRaisesRegex(ValueError, "no_reading"):
                dashboard.load_pools(self.pools_path)

    def test_a_usage_meter_names_the_row_it_reads(self):
        self.write(self.pools_path, pool_toml(
            dict(name="x", kind="weekly", meter="claude_usage")))
        with self.assertRaises(ValueError):
            dashboard.load_pools(self.pools_path)

    def test_the_minimax_meter_pool_names_its_quota_row_and_needs_one(self):
        self.write(self.pools_path, pool_toml(
            dict(name="MiniMax week", kind="weekly", meter="minimax",
                 reading="MiniMax week")))
        config = dashboard.load_pools(self.pools_path)
        self.assertEqual(config["pools"][0]["meter"], "minimax")
        self.write(self.pools_path, pool_toml(
            dict(name="MiniMax week", kind="weekly", meter="minimax")))
        with self.assertRaises(ValueError):
            dashboard.load_pools(self.pools_path)

    def test_the_codex_meter_pool_names_its_quota_row_and_needs_one(self):
        self.write(self.pools_path, pool_toml(
            dict(name="ChatGPT Plus week", kind="weekly", meter="codex",
                 reading="ChatGPT Plus week", target=99,
                 providers=["openai"])))
        config = dashboard.load_pools(self.pools_path)
        self.assertEqual(config["pools"][0]["meter"], "codex")
        self.write(self.pools_path, pool_toml(
            dict(name="ChatGPT Plus week", kind="weekly", meter="codex")))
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

    def test_a_quota_row_is_dated_by_its_own_read_time(self):
        # A kept row (a failed read) is rewritten with quota.json, so the
        # file's modification time would make a reading from before a
        # reset the newest one (F1057).
        self.write(os.path.join(self.dash, "quota.json"), json.dumps([
            {"pool": "Claude week", "used_pct": 99,
             "resets": "2026-10-30T08:00:00Z", "read_at": iso(3 * HOUR)}]))
        self.write(os.path.join(self.runs, "a", "usage.after"),
                   claude_panel(1, 4), age=HOUR)
        pool = self.pool(dashboard.refresh(self.env), "Claude week")
        self.assertEqual(pool["used_pct"], 4)
        self.assertEqual(pool["read_at"], iso(HOUR))

    def test_the_api_credit_pools_window_is_the_consoles_not_a_length(self):
        self.write(self.pools_path, pool_toml(
            dict(name="Anthropic API credit", kind="monthly",
                 meter="console_balance", reading="Anthropic API credit",
                 target=99, plan="Anthropic API promo credit")))
        self.write(os.path.join(self.dash, "quota.json"), json.dumps([
            {"pool": "Anthropic API credit", "used_pct": 12.5,
             "resets": "2026-12-10T00:00:00Z",
             "starts": "2026-11-07T01:46:14Z"}]), age=HOUR)
        pool = self.pool(dashboard.refresh(self.env), "Anthropic API credit")
        self.assertEqual(pool["used_pct"], 12.5)
        self.assertEqual(pool["resets"], "2026-12-10T00:00:00Z")
        self.assertEqual(pool["window_start"], "2026-11-07T01:46:14Z")

    def test_a_codex_pool_takes_its_reading_from_the_quota_record(self):
        self.write(self.pools_path, pool_toml(
            dict(name="ChatGPT Plus week", kind="weekly", meter="codex",
                 reading="ChatGPT Plus week", target=99,
                 providers=["openai"], plan="ChatGPT Plus", plan_usd=20)))
        self.write(os.path.join(self.dash, "quota.json"), json.dumps([
            {"pool": "ChatGPT Plus week", "used_pct": 83,
             "resets": "2026-11-11T10:42:00Z"}]), age=HOUR)
        pool = self.pool(dashboard.refresh(self.env), "ChatGPT Plus week")
        self.assertEqual(pool["used_pct"], 83)
        self.assertEqual(pool["target"], 99)
        self.assertEqual(pool["resets"], "2026-11-11T10:42:00Z")

    def test_a_subscription_pool_without_a_plan_is_flagged(self):
        self.write(self.pools_path, pool_toml(weekly()))
        pool = self.pool(dashboard.refresh(self.env), "Claude week")
        self.assertIn("no plan tier and price", pool["note"])

    def test_a_subscription_pool_with_a_plan_shows_it(self):
        self.write(self.pools_path, pool_toml(
            weekly(plan="Claude Max 5x", plan_usd=100)))
        pool = self.pool(dashboard.refresh(self.env), "Claude week")
        self.assertEqual(("Claude Max 5x", 100),
                         (pool["plan"], pool["plan_usd"]))
        self.assertNotIn("no plan", pool["note"])

    def test_a_credit_pool_needs_no_plan(self):
        self.assertIsNone(dashboard.plan_problem(
            dict(name="c", kind="credit", meter="deepseek_balance")))

    def test_a_plan_price_must_be_a_number(self):
        self.assertIn("plan_usd", dashboard.plan_problem(
            dict(name="w", kind="weekly", plan="Go", plan_usd="40")))

    def foreman_events(self, run, *readings):
        """A run's tokens.json: one claude session per (age, five, seven)."""
        sessions = []
        for n, (age, five, seven) in enumerate(readings, 1):
            sessions.append({"role": "fix", "name": "fix%d" % n,
                             "rate_limit": rate_limit(age, five, seven)})
        sessions.insert(0, {"role": "review", "name": "review1"})
        return self.write(os.path.join(self.runs, run, "tokens.json"),
                          json.dumps({"sessions": sessions}), age=0)

    def test_a_newer_rate_limit_event_beats_the_panel(self):
        self.write(os.path.join(self.runs, "a", "usage.after"),
                   claude_panel(1, 1), age=3 * HOUR)
        self.foreman_events("a", (HOUR, 0.02, 0.05))
        pool = self.pool(dashboard.refresh(self.env), "Claude week")
        self.assertEqual(pool["used_pct"], 5)
        self.assertEqual(pool["read_at"], iso(HOUR))
        self.assertEqual(pool["resets"], "2026-10-30T08:00:00Z")
        self.assertIn("a/tokens.json", pool["source"])
        self.assertIn("rate_limit_event", pool["source"])

    def test_a_newer_panel_beats_a_rate_limit_event(self):
        self.write(os.path.join(self.runs, "a", "usage.after"),
                   claude_panel(1, 7), age=HOUR)
        self.foreman_events("a", (3 * HOUR, 0.02, 0.05))
        pool = self.pool(dashboard.refresh(self.env), "Claude week")
        self.assertEqual(pool["used_pct"], 7)
        self.assertIn("usage.after", pool["source"])

    def test_the_newest_session_of_the_runs_gives_the_reading(self):
        self.foreman_events("a", (3 * HOUR, 0.02, 0.05), (HOUR, 0.02, 0.06))
        self.foreman_events("b", (2 * HOUR, 0.02, 0.055))
        pool = self.pool(dashboard.refresh(self.env), "Claude week")
        self.assertEqual(pool["used_pct"], 6)
        self.assertEqual(pool["read_at"], iso(HOUR))

    def test_the_five_hour_window_is_the_session_pool(self):
        self.write(self.pools_path, pool_toml(
            dict(name="Claude session", kind="session",
                 meter="claude_usage", reading="Claude session")))
        self.foreman_events("a", (HOUR, 0.16, 0.05))
        pool = self.pool(dashboard.refresh(self.env), "Claude session")
        self.assertEqual(pool["used_pct"], 16)
        self.assertEqual(pool["resets"], "2026-10-23T21:20:00Z")

    def test_a_run_without_a_reading_is_ignored(self):
        self.write(os.path.join(self.runs, "a", "usage.after"),
                   claude_panel(1, 2), age=HOUR)
        self.write(os.path.join(self.runs, "a", "tokens.json"),
                   json.dumps({"sessions": [{"role": "review"}]}))
        pool = self.pool(dashboard.refresh(self.env), "Claude week")
        self.assertEqual(pool["used_pct"], 2)

    def test_the_dashboards_own_quota_file_serves_when_nothing_is_newer(self):
        self.write(os.path.join(self.dash, "quota.json"), json.dumps([
            {"pool": "Claude week", "used_pct": 7,
             "resets": "2026-10-30T08:00:00Z"}]), age=2 * HOUR)
        pool = self.pool(dashboard.refresh(self.env), "Claude week")
        self.assertEqual(pool["used_pct"], 7)
        self.assertIn("quota.json", pool["source"])

    def session_from_quota_file(self, resets, week=None):
        """The session pool after a refresh whose quota.json, written an
        hour ago, holds a session row reset at `resets` (and `week`)."""
        self.write(self.pools_path, pool_toml(
            dict(name="Claude session", kind="session",
                 meter="claude_usage", reading="Claude session"),
            weekly()))
        rows = [{"pool": "Claude session", "used_pct": 27,
                 "resets": resets}]
        if week is not None:
            rows.append(week)
        self.write(os.path.join(self.dash, "quota.json"), json.dumps(rows),
                   age=HOUR)
        return dashboard.refresh(self.env)

    def session_history(self):
        path = os.path.join(self.dash, "pools_history.json")
        with open(path, encoding="utf-8") as f:
            return [h for h in json.load(f) if h["pool"] == "Claude session"]

    def test_a_reading_whose_reset_precedes_it_is_not_recorded(self):
        # F966: a row kept in quota.json past its reset took the file's
        # fresh time and was recorded as the current window.
        state = self.session_from_quota_file("2026-10-01T02:00:00Z")
        self.assertIsNone(self.pool(state, "Claude session")["used_pct"])
        self.assertEqual(self.session_history(), [])

    def test_a_reading_whose_reset_is_its_read_time_is_not_recorded(self):
        state = self.session_from_quota_file(iso(HOUR))
        self.assertIsNone(self.pool(state, "Claude session")["used_pct"])
        self.assertEqual(self.session_history(), [])

    def test_a_reading_whose_reset_follows_it_by_a_second_is_recorded(self):
        state = self.session_from_quota_file(iso(HOUR - 1))
        self.assertEqual(self.pool(state, "Claude session")["used_pct"], 27)
        self.assertEqual(len(self.session_history()), 1)

    def test_an_unreadable_reset_is_no_reading_and_spares_the_rest(self):
        # A reset that cannot be read cannot show its window open, so the
        # row is skipped like an ended one; the other pools still read.
        # Every usage meter's window resets, so a missing or empty reset
        # is unreadable too.
        for resets in ("soon", 123, "", None):
            with self.subTest(resets=resets):
                state = self.session_from_quota_file(resets, week={
                    "pool": "Claude week", "used_pct": 7,
                    "resets": "2026-10-30T08:00:00Z"})
                self.assertIsNone(
                    self.pool(state, "Claude session")["used_pct"])
                self.assertEqual(
                    self.pool(state, "Claude week")["used_pct"], 7)

    def test_an_ended_newer_row_gives_way_to_an_older_live_reading(self):
        # Read at 09:00Z, 02:00 Pacific: the panel's "6:20am" is 13:20Z.
        self.write(os.path.join(self.runs, "r", "usage.after"),
                   claude_panel(9, 2), age=3 * HOUR)
        state = self.session_from_quota_file("2026-10-01T02:00:00Z")
        pool = self.pool(state, "Claude session")
        self.assertEqual(pool["used_pct"], 9)
        self.assertIn("usage.after", pool["source"])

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
                   claude_panel(1, 2), age=HOUR)
        state = dashboard.refresh(self.env)
        self.assertEqual(self.pool(state, "Claude week")["used_pct"], 5)
        self.assertTrue(any("refused" in e for e in state["errors"]),
                        state["errors"])
        with open(os.path.join(self.dash, "pools_history.json"),
                  encoding="utf-8") as f:
            self.assertEqual(json.load(f), history)

    def test_small_weekly_falls_are_recorded_with_a_pool_note(self):
        # Russ saw agy's 56 -> 55 and 63 -> 62 on 2026-10-24. The
        # requested 2-point tolerance leaves one point beyond those falls.
        for previous, used in ((56, 55), (63, 62), (63, 61)):
            with self.subTest(previous=previous, used=used):
                name = "agy test week"
                reset = "2026-10-30T08:00:00Z"
                self.write(self.pools_path, pool_toml(dict(
                    name=name, kind="weekly", meter="agy",
                    reading="Gemini week")))
                self.write(os.path.join(self.dash, "pools_history.json"),
                           json.dumps([{"pool": name, "when": iso(2 * HOUR),
                                        "used_pct": previous,
                                        "resets": reset}]))
                self.write(os.path.join(self.dash, "quota.json"), json.dumps([
                    {"pool": "Gemini week", "used_pct": used,
                     "resets": reset}]), age=HOUR)
                state = dashboard.refresh(self.env)
                pool = self.pool(state, name)
                self.assertEqual(pool["used_pct"], used)
                self.assertIn(name, pool["note"])
                self.assertIn("fell by %d points" % (previous - used),
                              pool["note"])
                self.assertFalse(any("refused" in e for e in state["errors"]))
                with open(os.path.join(self.dash, "pools_history.json"),
                          encoding="utf-8") as f:
                    self.assertEqual(json.load(f)[-1]["used_pct"], used)

    def test_a_large_agy_fall_names_the_pool_not_claude(self):
        name = "agy test week"
        reading = {"used_pct": 60, "resets": "2026-10-30T08:00:00Z"}
        history = [{"when": iso(HOUR), "used_pct": 63,
                    "resets": reading["resets"]}]
        state = {"errors": []}
        got = dashboard.vet_reading(self.env, state, weekly(name), reading,
                                    history)
        self.assertEqual(got["used_pct"], 63)
        self.assertIn(name, state["errors"][0])
        self.assertNotIn("Claude", state["errors"][0])

    def test_a_recorded_reset_lets_the_pools_take_a_lower_reading(self):
        # F1057: after a reset token the pool reads the new, lower meter.
        reading = {"used_pct": 0, "resets": "2026-10-30T08:00:00Z"}
        history = [{"when": iso(2 * HOUR), "used_pct": 99,
                    "resets": reading["resets"]}]
        self.write(os.path.join(self.dash, "meter_resets.json"), json.dumps([
            {"pool": "Claude week", "at": iso(HOUR), "by": "russ",
             "why": "Max weekly reset token"}]))
        state = {"errors": []}
        got = dashboard.vet_reading(self.env, state, weekly("Claude week"),
                                    reading, history)
        self.assertEqual(got["used_pct"], 0)
        self.assertEqual(state["errors"], [])

    def test_an_unreadable_reset_record_excuses_no_fall_in_the_pools(self):
        reading = {"used_pct": 0, "resets": "2026-10-30T08:00:00Z"}
        history = [{"when": iso(2 * HOUR), "used_pct": 99,
                    "resets": reading["resets"]}]
        self.write(os.path.join(self.dash, "meter_resets.json"), "{not json")
        state = {"errors": []}
        got = dashboard.vet_reading(self.env, state, weekly("Claude week"),
                                    reading, history)
        self.assertEqual(got["used_pct"], 99)
        self.assertEqual(len(state["errors"]), 1)
        self.assertIn("refused Claude week 0%", state["errors"][0])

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

    def test_a_refresh_writes_the_cost_measurements_of_the_logged_turns(self):
        # The measurements are a function of each new reading, so the
        # refresh that folds the readings writes them (F949): no timer.
        self.write(self.pools_path, pool_toml(
            weekly(providers=["test"]), lane_roots=[self.new_lanes]))
        resets = "2026-10-24T08:00:00Z"
        self.write(os.path.join(self.dash, "pools_history.json"), json.dumps(
            [{"pool": "Claude week", "when": iso(2 * HOUR), "used_pct": 10,
              "resets": resets},
             {"pool": "Claude week", "when": iso(HOUR), "used_pct": 20,
              "resets": resets}]))
        sessions = os.path.join(self.root, "sessions")
        state = self.write(os.path.join(sessions, "foreman-20.session.json"),
                           json.dumps({"model": "test/model",
                                       "backend": "opencode"}))
        def stamp(seconds_before):
            return int((NOW.timestamp() - seconds_before) * 1000)

        self.write(state + ".turns.jsonl", "\n".join(json.dumps(event) for
            event in ({"type": "dcfs_turn", "event": "start",
                       "timestamp": stamp(HOUR + 1800)},
                      {"type": "step_start", "timestamp": stamp(HOUR + 1790)},
                      {"type": "step_finish", "timestamp": stamp(HOUR + 1200),
                       "part": {"tokens": {"cache": {"read": 1000000}}}})))
        env = dataclasses.replace(
            self.env, sessions=sessions,
            projects_dir=os.path.join(self.root, "projects"),
            main_repo="/checkout/dircachefs")

        dashboard.refresh(env)

        with open(os.path.join(self.dash, "cost_measurements.json"),
                  encoding="utf-8") as f:
            body = json.load(f)
        self.assertEqual(
            [(s["pool"], round(s["points"], 6)) for s in body["samples"]],
            [("Claude week", 10.0)])
        self.assertEqual(body["funding"]["sources"]["runs"], self.runs)
        # Main 400: Main's own transcripts price the root of every chain.
        self.assertEqual(body["funding"]["sources"]["main_transcripts"],
                         os.path.join(self.root, "projects",
                                      "-checkout-dircachefs"))

    def test_the_turn_logs_are_read_before_the_refresh_takes_the_lock(self):
        # F1000: reading the coordinators' turn logs and Main's transcripts
        # is slow and the dashboard lock holds up every other writer, so
        # the refresh reads them before it takes the lock and the locked
        # measure reads only what grew since.
        sessions = os.path.join(self.root, "sessions")
        state = self.write(os.path.join(sessions, "foreman-20.session.json"),
                           json.dumps({"model": "test/model",
                                       "backend": "opencode"}))
        self.write(state + ".turns.jsonl", json.dumps(
            {"type": "dcfs_turn", "event": "start",
             "timestamp": int((NOW.timestamp() - HOUR) * 1000)}) + "\n")
        projects = os.path.join(self.root, "projects")
        self.write(os.path.join(
            dashboard.admission.funding.main_transcripts(
                projects, "/checkout/dircachefs"),
            "main.jsonl"), json.dumps({"type": "user"}) + "\n")
        env = dataclasses.replace(
            self.env, sessions=sessions, projects_dir=projects,
            main_repo="/checkout/dircachefs")
        cache = os.path.join(self.dash, "turn_log_offsets")
        main_offsets = os.path.join(self.dash,
                                    dashboard.admission.MAIN_OFFSETS)
        seen = []
        lock = dashboard.lanes.lock

        def locked(*args, **kwargs):
            seen.append((sorted(os.listdir(cache)) if os.path.isdir(cache)
                         else [], os.path.exists(main_offsets)))
            return lock(*args, **kwargs)

        with mock.patch.object(dashboard.lanes, "lock", locked):
            self.assertEqual(dashboard.main(["refresh"], io.StringIO(),
                                            io.StringIO(), env=env), 0)
        self.assertEqual(seen[0],
                         (["foreman-20.session.json.turns.jsonl.json"], True))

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

    def test_the_live_agy_read_gets_no_stdin(self):
        # agy -p /usage given the caller's open stdin can wait on it forever
        # (the hang of 2026-10-27); the prompt is the argument.
        self.runner.on(("tools/agents/claude_usage.py",), claude_panel(2, 9))
        self.runner.on(("agy", "-p", "/usage"), read_fixture("agy_usage.txt"))
        dashboard.refresh(self.env, read_meters=True)
        calls = [kw for cmd, kw in zip(self.runner.calls, self.runner.kwargs)
                 if cmd == ["agy", "-p", "/usage"]]
        self.assertEqual(len(calls), 1)
        self.assertEqual(calls[0].get("stdin"), subprocess.DEVNULL)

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


def seed_pools():
    """The [[pool]] tables of the tracked tools/agents/config/pools.toml, as
    load_pools reads them with no local file."""
    seed = model_chain.config_seed("pools.toml")
    with tempfile.TemporaryDirectory() as home:
        return dashboard.load_pools(seed, home)["pools"]


def free_tier(**extra):
    return dict(name="OpenCode free tier", kind="daily",
                meter="availability_mark", mark="opencode", **extra)


def workers_ai(**extra):
    return dict(name="Cloudflare Workers AI daily", kind="daily",
                meter="cloudflare", reading="Cloudflare Workers AI daily",
                target=foreman.CLOUDFLARE_CEILING_PCT, **extra)


class QuotaListTest(unittest.TestCase):
    """Every reading dashboard_lanes.quota writes has a pool, and
    every pool has a reading or says why it has none (`no_reading`)."""

    def test_the_seed_has_no_retired_argon_pool(self):
        self.assertNotIn("Gemini 4 Argon week",
                         [pool["name"] for pool in seed_pools()])

    def test_the_seed_pools_and_the_quota_readings_match(self):
        self.assertEqual(
            dashboard.quota_gaps(seed_pools(), dashboard.lanes.POOL_ORDER),
            [])

    def test_the_seed_says_why_the_claude_session_has_no_row(self):
        # Claude Code has reported no five-hour window since 2026-11-01, so
        # quota.json has every row a meter can write but that one.
        rows = [r for r in dashboard.lanes.POOL_ORDER
                if r != "Claude session"]
        self.assertEqual(dashboard.quota_gaps(seed_pools(), rows), [])

    def test_a_reading_with_no_pool_is_named(self):
        # The Workers AI day was read but judged by no pool.
        self.assertEqual(
            dashboard.quota_gaps([weekly()], [
                "Claude week", "Cloudflare Workers AI daily"]),
            ["the reading 'Cloudflare Workers AI daily' has no [[pool]]"])

    def test_the_go_month_pool_is_judged_by_the_go_month_reading(self):
        # The pool "OpenCode Go" reads the window `month`, the
        # line quota names "OpenCode Go month".
        self.assertEqual(dashboard.quota_gaps(go_pools(), [
            "OpenCode Go five-hour", "OpenCode Go week",
            "OpenCode Go month"]), [])

    def test_a_pool_judged_by_a_reading_no_meter_writes_is_named(self):
        pool = dict(name="Missing week", kind="weekly", meter="agy",
                    reading="Missing week")
        self.assertEqual(dashboard.quota_gaps([pool], []), [
            "the pool 'Missing week' is judged by the reading "
            "'Missing week', which no meter writes"])
        self.assertEqual(dashboard.quota_gaps(
            [dict(pool, no_reading="the meter no longer reports this pool")],
            []), [])

    def test_a_pool_no_meter_reads_says_why(self):
        # An availability mark is no reading of the pool's use.
        self.assertEqual(dashboard.quota_gaps([free_tier()], []), [
            "the pool 'OpenCode free tier' has no meter reading and no "
            "no_reading to say why"])
        self.assertEqual(dashboard.quota_gaps(
            [free_tier(no_reading="OpenCode publishes no meter")], []), [])

    def test_a_credit_is_read_by_its_own_meter(self):
        deepseek = dict(name="DeepSeek credit", kind="credit",
                        meter="deepseek_balance", provider="deepseek")
        self.assertEqual(dashboard.quota_gaps([deepseek], []), [])

    def test_the_workers_ai_target_is_foremans_ceiling(self):
        # The seed copies foreman's Workers AI ceiling as the pool's target;
        # this keeps the copy from drifting.
        pools = [p for p in seed_pools()
                 if p["name"] == "Cloudflare Workers AI daily"]
        self.assertEqual([p["target"] for p in pools],
                         [foreman.CLOUDFLARE_CEILING_PCT])


class QuotaListRefreshTest(Fixture):

    def test_a_quota_row_that_is_not_an_object_is_skipped(self):
        # A row that is not an object is no reading: the check skips it, and
        # so does meter_candidates, which newest_reading reads.
        self.write(self.pools_path, pool_toml(
            free_tier(no_reading="no meter"), weekly()))
        self.write(os.path.join(self.dash, "quota.json"), json.dumps([
            1, {"pool": "Claude week", "used_pct": 3,
                "resets": "2026-10-30T08:00:00Z"}]), age=HOUR)
        state = dashboard.refresh(self.env)
        self.assertNotIn("pools", state["stale"])
        self.assertFalse([e for e in state["errors"]
                          if e.startswith("pools:")], state["errors"])

    def test_a_quota_row_with_no_pool_name_is_skipped(self):
        # A row that names no pool names no reading, so no gap is reported.
        self.write(self.pools_path, pool_toml(weekly()))
        self.write(os.path.join(self.dash, "quota.json"), json.dumps([
            {"pool": "Claude week", "used_pct": 3,
             "resets": "2026-10-30T08:00:00Z"},
            {"used_pct": 3}]), age=HOUR)
        state = dashboard.refresh(self.env)
        self.assertFalse([e for e in state["errors"]
                          if e.startswith("pools:")], state["errors"])

    def test_a_reading_with_no_pool_is_an_error_of_the_refresh(self):
        # The local pools file drifts from the meters with no test to
        # catch it, so the refresh says so.
        self.write(os.path.join(self.dash, "quota.json"), json.dumps([
            {"pool": "Claude week", "used_pct": 3,
             "resets": "2026-10-30T08:00:00Z"},
            {"pool": "Cloudflare Workers AI daily", "used_pct": 29.5,
             "resets": "2026-10-24T00:00:00Z"}]), age=HOUR)
        state = dashboard.refresh(self.env)
        self.assertIn("pools: the reading 'Cloudflare Workers AI daily' has "
                      "no [[pool]]", state["errors"])

    def test_a_pool_whose_reading_quota_json_lacks_is_an_error(self):
        # Claude Code stopped reporting the five-hour window, so quota.json
        # has no Claude session row, though a meter could write one.
        session = dict(name="Claude session", kind="session",
                       meter="claude_usage", reading="Claude session")
        self.write(self.pools_path, pool_toml(weekly(), session))
        self.write(os.path.join(self.dash, "quota.json"), json.dumps([
            {"pool": "Claude week", "used_pct": 3,
             "resets": "2026-10-30T08:00:00Z"}]), age=HOUR)
        state = dashboard.refresh(self.env)
        self.assertEqual([e for e in state["errors"]
                          if e.startswith("pools:")],
                         ["pools: the pool 'Claude session' is judged by "
                          "the reading 'Claude session', which no meter "
                          "writes"])
        self.write(self.pools_path, pool_toml(weekly(), dict(
            session, no_reading="no five-hour window reported")))
        state = dashboard.refresh(self.env)
        self.assertFalse([e for e in state["errors"]
                          if e.startswith("pools:")], state["errors"])

    def test_a_cloudflare_pool_reads_the_workers_ai_day(self):
        self.write(self.pools_path, pool_toml(workers_ai()))
        self.write(os.path.join(self.dash, "quota.json"), json.dumps([
            {"pool": "Cloudflare Workers AI daily", "used_pct": 29.5,
             "resets": "2026-10-24T00:00:00Z"}]), age=HOUR)
        state = dashboard.refresh(self.env)
        pool = self.pool(state, "Cloudflare Workers AI daily")
        self.assertEqual(pool["used_pct"], 29.5)
        self.assertFalse([e for e in state["errors"]
                          if e.startswith("pools:")], state["errors"])


GO_NOW = "2026-10-24T08:00:00Z"


def go_pools():
    """The three Go windows as pools (pools.example.toml has the same)."""
    return (dict(name="OpenCode Go five-hour", kind="session",
                 meter="opencode_go", window="fiveHour"),
            dict(name="OpenCode Go week", kind="weekly",
                 meter="opencode_go", window="week", target=95),
            dict(name="OpenCode Go", kind="monthly",
                 meter="opencode_go", window="month", target=95))


class GoMeterPoolsTest(Fixture):
    """The OpenCode Go meter feeds one pool per window."""

    def setUp(self):
        super().setUp()
        self.now = GO_NOW
        self.calls = 0
        self.status = self.parse(json.loads(
            read_fixture("opencode_go_status.json")))
        self.write(self.pools_path, pool_toml(
            *go_pools(), lane_roots=[self.new_lanes]))

        def read():
            self.calls += 1
            if isinstance(self.status, Exception):
                raise self.status
            return self.status

        self.go_meter = read

    def parse(self, status):
        return opencode_go.parse_status(json.dumps(status))

    def history(self):
        with open(os.path.join(self.dash, "pools_history.json"),
                  encoding="utf-8") as f:
            return json.load(f)

    def used(self, window, fraction):
        status = json.loads(read_fixture("opencode_go_status.json"))
        meter = status["access"]["meters"][window]
        meter["usedMicroCents"] = str(
            int(int(meter["limitMicroCents"]) * fraction))
        return status

    def test_each_window_is_a_pool_row_with_its_use_and_reset(self):
        state = dashboard.refresh(self.env)
        five = self.pool(state, "OpenCode Go five-hour")
        week = self.pool(state, "OpenCode Go week")
        month = self.pool(state, "OpenCode Go")
        self.assertAlmostEqual(five["used_pct"], 12.007, 3)
        self.assertAlmostEqual(week["used_pct"], 4.803, 3)
        self.assertAlmostEqual(month["used_pct"], 2.401, 3)
        self.assertEqual(five["resets"], "2026-10-24T12:26:58Z")
        self.assertEqual(week["resets"], "2026-10-26T00:00:00Z")
        self.assertEqual(month["resets"], "2026-11-24T07:20:38Z")
        for row in (five, week, month):
            self.assertEqual(row["read_at"], GO_NOW)
            self.assertIn("opencode.ai/console/api/go/status", row["source"])
        self.assertEqual(five["status"], "available")

    def test_a_window_starts_where_the_service_says_not_a_fixed_length(self):
        # The month here is 31 days; the pool's default would be 30.
        state = dashboard.refresh(self.env)
        self.assertEqual(self.pool(state, "OpenCode Go week")["window_start"],
                         "2026-10-19T00:00:00Z")
        self.assertEqual(self.pool(state, "OpenCode Go")["window_start"],
                         "2026-10-24T07:20:38Z")

    def test_the_meter_is_read_once_for_all_three_windows(self):
        dashboard.refresh(self.env)
        self.assertEqual(self.calls, 1)

    def test_no_go_pool_reads_no_meter(self):
        self.write(self.pools_path, pool_toml(weekly()))
        dashboard.refresh(self.env)
        self.assertEqual(self.calls, 0)

    def test_a_used_up_window_is_exhausted(self):
        self.status = self.parse(self.used("week", 1.0))
        state = dashboard.refresh(self.env)
        self.assertEqual(self.pool(state, "OpenCode Go week")["status"],
                         "exhausted")
        self.assertEqual(self.pool(state, "OpenCode Go week")["used_pct"], 100)

    def test_a_used_up_five_hour_window_is_exhausted(self):
        self.status = self.parse(self.used("fiveHour", 1.0))
        state = dashboard.refresh(self.env)
        self.assertEqual(self.pool(state, "OpenCode Go five-hour")["status"],
                         "exhausted")

    def test_an_unstarted_five_hour_window_is_available_with_no_reset(self):
        status = json.loads(read_fixture("opencode_go_status.json"))
        status["access"]["meters"]["fiveHour"].update(
            startsAt=None, resetsAt=None, usedMicroCents="0")
        self.status = self.parse(status)
        five = self.pool(dashboard.refresh(self.env), "OpenCode Go five-hour")
        self.assertEqual((five["status"], five["used_pct"], five["resets"]),
                         ("available", 0, None))
        # A reading with no reset is no pace, and nothing reads it back.
        self.assertNotIn("OpenCode Go five-hour",
                         [r["pool"] for r in self.history()])

    def test_a_reader_that_fails_is_reported_and_the_rows_are_unread(self):
        self.status = opencode_go.GoMeterError(
            "Go status: the response has no access (no Go subscription)")
        state = dashboard.refresh(self.env)
        for name in ("OpenCode Go five-hour", "OpenCode Go week",
                     "OpenCode Go"):
            row = self.pool(state, name)
            self.assertEqual((row["status"], row["used_pct"]),
                             ("no reading", None))
        self.assertEqual(
            [e for e in state["errors"] if "Go status" in e],
            ["pools: Go status: the response has no access "
             "(no Go subscription)"])
        self.assertEqual(self.calls, 1)
        self.assertNotIn("pools", state["stale"])

    def test_a_reading_joins_the_history_once_per_pool(self):
        dashboard.refresh(self.env)
        dashboard.refresh(self.env)
        self.assertEqual(sorted(r["pool"] for r in self.history()),
                         ["OpenCode Go", "OpenCode Go five-hour",
                          "OpenCode Go week"])

    def test_a_mark_on_the_provider_pauses_its_pool(self):
        pools = list(go_pools())
        pools[1] = dict(pools[1], mark="opencode-go")
        self.write(self.pools_path, pool_toml(*pools))
        self.write(self.avail, json.dumps({"marks": {"opencode-go": {
            "reason": "Go usage limit exceeded",
            "until": "2026-10-24T13:00:00Z"}}}))
        state = dashboard.refresh(self.env)
        self.assertEqual(self.pool(state, "OpenCode Go week")["status"],
                         "paused")

    def test_the_text_view_shows_the_three_windows(self):
        state = dashboard.refresh(self.env)
        text = dashboard.render_text(state, UTC)
        lines = [l for l in text.splitlines() if "OpenCode Go" in l]
        self.assertEqual(len(lines), 3, lines)
        for line in lines:
            self.assertIn("resets", line)
        self.assertIn("12%", text)

    def test_the_default_reader_reads_the_database_under_home(self):
        # No database under this home: the reader's own error is the reason,
        # and nothing reaches the network.
        self.go_meter = None
        env = dataclasses.replace(self.env, environ={"HOME": self.root})
        state = dashboard.refresh(env)
        self.assertTrue(any("opencode.db" in e for e in state["errors"]),
                        state["errors"])
        self.assertEqual(self.pool(state, "OpenCode Go week")["status"],
                         "no reading")


class LoadGoPoolsTest(Fixture):

    def load(self, *pools):
        self.write(self.pools_path, pool_toml(*pools))
        return dashboard.load_pools(self.pools_path)

    def test_the_example_config_has_the_three_go_windows(self):
        config = dashboard.load_pools(
            os.path.join(TESTDATA, "pools.example.toml"))
        windows = {p["name"]: p["window"] for p in config["pools"]
                   if p["meter"] == "opencode_go"}
        self.assertEqual(windows, {
            "OpenCode Go five-hour": "fiveHour",
            "OpenCode Go week": "week",
            "OpenCode Go": "month"})

    def test_the_go_pools_load(self):
        self.assertEqual(len(self.load(*go_pools())["pools"]), 3)

    def test_a_go_pool_needs_a_known_window(self):
        for window in (None, "year", "week "):
            pool = dict(go_pools()[1])
            if window is None:
                del pool["window"]
            else:
                pool["window"] = window
            with self.subTest(window=window):
                with self.assertRaisesRegex(ValueError, "window"):
                    self.load(pool)


class ForemanArgvTest(unittest.TestCase):

    def test_value_flags_before_positionals_do_not_become_the_step(self):
        flags = (
            "--role", "--pin-model", "--review-backend", "--compact-above",
            "--opencode-bin", "--model-chain-cmd", "--reserve-cmd",
            "--admission-cmd", "--cloudflare-cmd", "--dashboard-cmd",
            "--wake-cmd", "--deferred-dir", "--deferred-id", "--notify",
            "--lane-sandbox", "--lane-sandbox-launcher",
        )
        for flag in flags:
            for option in ([flag, "value"], [flag + "=value"]):
                with self.subTest(option=option):
                    got = dashboard.parse_foreman_argv(
                        ["python3", "foreman.py", *option,
                         "step", "lane", "branch", "prompt"])
                    self.assertEqual(got["step"], "step")
                    self.assertEqual(got["lane"], "lane")
                    self.assertEqual(got["branch"], "branch")

    def test_double_dash_leaves_only_positionals(self):
        got = dashboard.parse_foreman_argv(
            ["python3", "foreman.py", "--model=actual", "--",
             "--read-only", "--model=positional", "--single", "prompt"])
        self.assertEqual(got["step"], "--read-only")
        self.assertEqual(got["lane"], "--model=positional")
        self.assertEqual(got["branch"], "--single")
        self.assertEqual(got["mode"], "orchestrator")
        self.assertEqual(got["model"], "actual")

    def test_the_recorded_single_claude_run(self):
        argv = ("python3 -I tools/agents/foreman.py 25.94 "
                "/home/russ/Sources/dircachefs/lanes/lane-5 step-25.94a "
                "/home/russ/.cache/dcfs/foreman-prompts/25.94a.md --single "
                "--backend claude --model sonnet --effort high --parent "
                "25.94 --min-weekly-pct 10 --out "
                "/home/russ/.cache/dcfs/foreman-runs/25.94a").split()
        got = dashboard.parse_foreman_argv(argv)
        self.assertEqual(got["step"], "25.94")
        self.assertEqual(got["parent"], "25.94")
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

    def test_a_reservation_id_before_the_positionals_takes_its_value(self):
        # The starter's argv may put --reservation-id K anywhere; its
        # value is no step, lane or branch.
        argv = ["python3", "foreman.py", "--reservation-id", "K", "25.33",
                "/l/lane-2", "step-25.33", "/p.md", "--single"]
        got = dashboard.parse_foreman_argv(argv)
        self.assertEqual(
            (got["step"], got["lane"], got["branch"]),
            ("25.33", "/l/lane-2", "step-25.33"))

    def test_other_programs_are_not_foreman(self):
        self.assertIsNone(dashboard.parse_foreman_argv(
            ["vim", "tools/agents/foreman.py"]))
        self.assertIsNone(dashboard.parse_foreman_argv(
            ["python3", "-I", "tools/agents/foreman_test.py"]))


class CollectLanesTest(Fixture):

    def lane_setup(self):
        self.boot_time(NOW - datetime.timedelta(days=3))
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

    def test_sessions_kept_by_the_first_slice_still_list_as_subagents(self):
        # state.json written before the sessions carried `subagent`: all of
        # its sessions were subagents. The service is down, so they serve.
        _, _, lane3, _ = self.lane_setup()
        self.write(os.path.join(self.dash, "state.json"), json.dumps({
            "opencode": [{
                "id": "ses_1", "agent": "dcfs-mechanical",
                "provider": "yubaba", "model": "qwen3.8-27b",
                "variant": "medium", "updated": iso(300),
                "directory": lane3, "title": "t"}]}))
        state = dashboard.refresh(self.env)
        self.assertIn("opencode", state["stale"])
        rows = {r["lane"]: r for r in state["lanes"]}
        self.assertEqual([w["agent"] for w in rows["lane-3"]["workers"]],
                         ["dcfs-mechanical"])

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
                         "awaiting merge (orchestrator)")
        self.assertEqual(rows["lane-3"]["ahead"], 3)
        self.assertTrue(rows["lane-3"]["dirty"])
        self.assertEqual(rows["lane-4"]["state"], "idle")
        self.assertFalse(rows["lane-4"]["dirty"])

    def test_the_main_repository_is_only_read(self):
        # Nothing but the runner writes the main repository
        # (docs/plan/notes/lane-containment-deploy-2026-10-31.md): the
        # collector fetches nothing into it, and main's git reads the lane's
        # objects through an alternate object directory.
        _, _, lane3, _ = self.lane_setup()
        self.git_answers(lane3, ahead="3\n")
        dashboard.refresh(self.env)
        main_calls = [c for c in self.runner.calls
                      if c[:3] == ["git", "-C", self.main_repo]]
        self.assertTrue(main_calls)
        for call in main_calls:
            self.assertNotIn("fetch", call)
            self.assertFalse(any("refs/dashboard" in word for word in call),
                             call)
        counted = [i for i, c in enumerate(self.runner.calls)
                   if c[:3] == ["git", "-C", self.main_repo]
                   and "--count" in c and "main.." + HEAD_OF_LANE in c]
        self.assertTrue(counted)
        alternates = {
            self.runner.kwargs[i]["env"][ALTERNATES]
            for i in counted}
        self.assertIn(os.path.join(lane3, ".git", "objects"), alternates)

    def squashed_lane(self, branch_subjects, main_subjects):
        """lane-3 ahead of main by its subjects, given main's; its row."""
        _, _, lane3, _ = self.lane_setup()
        self.git_answers(lane3, ahead="%d\n" % len(
            branch_subjects.splitlines()), branch_subjects=branch_subjects,
            main_subjects=main_subjects)
        return {r["lane"]: r for r in dashboard.refresh(self.env)["lanes"]}[
            "lane-3"]

    def test_a_branch_whose_step_was_squashed_into_main_is_merged(self):
        # The merge procedure (process 4a) landed a slice as one squashed
        # commit until 2026-11-28, so none of such a branch's commits is an
        # ancestor of main.
        row = self.squashed_lane(
            "25.94a: tests: fail first\n25.94a: code: the fix\n",
            "25.94a: tools: the fix, squashed\n25.93: older step\n")
        self.assertEqual(row["state"], "idle")
        self.assertEqual(row["ahead"], 2)

    def test_a_branch_whose_step_is_not_on_main_awaits_merge(self):
        # Other steps whose names merely begin like the branch's step.
        row = self.squashed_lane(
            "25.94a: tests: fail first\n",
            "25.94: other step\n25.94ab: another\n25.94a tools: no colon\n")
        self.assertEqual(row["state"], "awaiting merge (orchestrator)")

    def test_a_branch_with_a_commit_of_a_step_not_on_main_awaits_merge(self):
        row = self.squashed_lane(
            "25.94a: code: squashed\n25.94b: code: new work\n",
            "25.94a: tools: the fix, squashed\n")
        self.assertEqual(row["state"], "awaiting merge (orchestrator)")

    def test_a_prefix_that_is_no_step_is_not_a_match(self):
        # Main has many subjects like "plan: ..." and "docs: ...".
        row = self.squashed_lane(
            "plan: x\ndocs: fix\n",
            "plan: y\ndocs: other\n25.93: older step\n")
        self.assertEqual(row["state"], "awaiting merge (orchestrator)")

    def test_a_bare_phase_number_is_no_step_and_no_match(self):
        row = self.squashed_lane("25: phase work\n", "25: other work\n")
        self.assertEqual(row["state"], "awaiting merge (orchestrator)")

    def test_a_branch_commit_naming_no_step_awaits_merge(self):
        # Even when main has a subject with no step either.
        row = self.squashed_lane(
            "25.94a: code: squashed\nfixup of the above\n",
            "25.94a: tools: the fix, squashed\nfixup of something\n")
        self.assertEqual(row["state"], "awaiting merge (orchestrator)")

    def test_a_subject_search_that_fails_says_why(self):
        _, _, lane3, _ = self.lane_setup()
        self.git_answers(lane3, ahead="1\n")
        self.runner.on(("-C", self.main_repo, "log", "--format=%s", "main"),
                       "", returncode=128, stderr="bad revision main")
        row = {r["lane"]: r for r in dashboard.refresh(self.env)["lanes"]}[
            "lane-3"]
        self.assertEqual(row["state"], "unknown")
        self.assertIn("bad revision main", row["ahead_error"])

    def test_the_callers_alternate_object_directories_are_kept(self):
        _, _, lane3, _ = self.lane_setup()
        self.git_answers(lane3, ahead="1\n")
        with mock.patch.dict(os.environ, {ALTERNATES: "/other/objects"}):
            dashboard.refresh(self.env)
        values = {kw["env"][ALTERNATES] for kw in self.runner.kwargs
                  if "env" in kw}
        self.assertIn("/other/objects" + os.pathsep
                      + os.path.join(lane3, ".git", "objects"), values)

    def test_a_count_that_fails_says_why(self):
        _, _, lane3, _ = self.lane_setup()
        self.runner.on(("-C", lane3, "rev-parse", "HEAD"), "",
                       returncode=128, stderr="not a git repository")
        rows = {r["lane"]: r for r in dashboard.refresh(self.env)["lanes"]}
        self.assertIsNone(rows["lane-3"]["ahead"])
        self.assertIn("not a git repository", rows["lane-3"]["ahead_error"])
        self.assertEqual(rows["lane-3"]["state"], "unknown")
        self.assertIsNone(rows["lane-4"]["ahead_error"])

    def test_a_failing_git_leaves_ahead_and_dirty_unknown(self):
        _, _, lane3, _ = self.lane_setup()
        self.runner.on(("-C", self.main_repo, "rev-list", "--count"), "",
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


def question_row(number, owner, what, status):
    return "F%d\t2026-11-07\t%s\tnow\t%s\t%s\n" % (
        number, owner, what, status)


QUESTION_ROWS = [
    question_row(1, "Dijkstra (containment)",
                 "russ asks (2026-11-07 18:50): Is the old one answered?",
                 "done: answered 2026-11-07 18:55: not yet: F348 first"),
    question_row(2, "Hopper (tooling)",
                 "russ asks (2026-11-07 19:10): A newer open one?",
                 "open: Main is looking"),
    question_row(3, "Backus (mechanization)",
                 "russ asks (2026-11-06 21:15): An older partial one",
                 "open: partial: half done: a: b"),
    question_row(4, "Hopper (tooling)", "an ordinary follow-up",
                 "open"),
]


class QuestionsFromFollowupsTest(unittest.TestCase):

    def rows(self, lines):
        rows, problems = followups.parse(FOLLOWUPS_HEADER + "".join(lines))
        self.assertEqual(problems, [])
        return rows

    def test_rows_come_newest_first_with_state_and_answer_time(self):
        found = dashboard.questions_from_followups(
            self.rows(QUESTION_ROWS))

        self.assertEqual([r["asked"] for r in found],
                         ["2026-11-07 19:10", "2026-11-07 18:50",
                          "2026-11-06 21:15"])
        self.assertEqual([r["state"] for r in found],
                         ["open", "answered", "partial"])
        self.assertEqual(found[1]["answered_at"], "2026-11-07 18:55")
        self.assertEqual(found[1]["text"], "not yet: F348 first")
        self.assertIsNone(found[0]["answered_at"])
        self.assertEqual(found[2]["text"], "half done: a: b")
        self.assertEqual(found[0]["owner"], "Hopper (tooling)")
        self.assertEqual(found[0]["question"], "A newer open one?")
        self.assertEqual(found[0]["id"], "F2")

    def test_a_superseded_question_is_not_listed(self):
        gone = question_row(5, "o (x)", "russ asks (2026-11-07 19:30): q",
                            "superseded: asked again as F2")

        found = dashboard.questions_from_followups(
            self.rows(QUESTION_ROWS + [gone]))

        self.assertEqual(len(found), 3)

    def test_a_row_without_the_marker_is_not_a_question(self):
        found = dashboard.questions_from_followups(
            self.rows(QUESTION_ROWS[3:]))

        self.assertEqual(found, [])

    def test_a_marker_row_that_does_not_fit_is_refused_with_its_id(self):
        for what, status, word in (
                ("russ asks (7 Nov): q", "open: x", "asked"),
                ("russ asks (2026-11-07 19:20) q", "open: x", "asked"),
                ("russ asks (2026-11-07 19:20): q", "done: finished",
                 "answered"),
                ("russ asks (2026-11-07 19:20): q",
                 "done: answered 2026-11-07 19:30: ", "answer"),
                ("russ asks (2026-11-07 19:20): q",
                 "done: answered 2026-11-07 19:10: x", "before")):
            with self.subTest(what=what, status=status):
                rows = self.rows([question_row(9, "o (x)", what, status)])
                with self.assertRaisesRegex(ValueError, "F9.*" + word):
                    dashboard.questions_from_followups(rows)


class CollectQuestionsTest(Fixture):

    def test_the_marker_rows_of_followups_are_the_dataset(self):
        self.plan_rows(
            FOLLOWUPS_HEADER + "".join(QUESTION_ROWS))

        state = dashboard.refresh(self.env)

        self.assertEqual([r["state"] for r in state["questions"]],
                         ["open", "answered", "partial"])
        self.assertFalse(
            [e for e in state["errors"] if e.startswith("questions")])

    def test_a_malformed_marker_row_keeps_the_last_good_dataset(self):
        self.plan_rows(
            FOLLOWUPS_HEADER + "".join(QUESTION_ROWS))
        dashboard.refresh(self.env)
        bad = question_row(9, "o (x)", "russ asks (soon): q", "open")
        self.plan_rows(
            FOLLOWUPS_HEADER + "".join(QUESTION_ROWS) + bad)

        state = dashboard.refresh(self.env)

        self.assertEqual(len(state["questions"]), 3)
        self.assertIn("questions", state["stale"])
        self.assertTrue(
            [e for e in state["errors"] if e.startswith("questions")])


class CollectWaitingTest(Fixture):

    def test_open_rows_only_and_a_branch_awaiting_merge_is_not_russs(self):
        self.write(os.path.join(self.main_repo, "docs", "plan",
                                "questions.tsv"),
                   QuestionsTest.HEADER
                   + "q1\t2026-10-22\tquestion\tShip the page?\tyes\topen\n"
                   + "q2\t2026-10-21\tapproval\tBlob\t\tapproved\n")
        lane = self.make_lane(self.new_lanes, 3, "step-25.94a")
        self.git_answers(lane, ahead="2\n")
        waiting = dashboard.refresh(self.env)["waiting"]
        self.assertEqual([(w["kind"], w["id"]) for w in waiting],
                         [("question", "q1")])
        self.assertEqual(waiting[0]["provisional"], "yes")
        self.assertEqual(waiting[0]["since"], "2026-10-22")
        lanes = dashboard.refresh(self.env)["lanes"]
        self.assertEqual(lanes[0]["state"], "awaiting merge (orchestrator)")

    def test_a_permission_denial_and_an_account_matter_wait_on_russ(self):
        self.write(os.path.join(self.main_repo, "docs", "plan",
                                "questions.tsv"),
                   QuestionsTest.HEADER
                   + "d1\t2026-10-23\tdenial\tbazel was denied\t\topen\n"
                   + "a1\t2026-10-23\tapproval\tTop up the credit?\t\t"
                   "open\n"
                   + "r1\t2026-10-20\treview\tOld review\t\tclosed\n")
        waiting = dashboard.refresh(self.env)["waiting"]
        self.assertEqual([(w["kind"], w["id"]) for w in waiting],
                         [("denial", "d1"), ("approval", "a1")])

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
            "2026-10-18\t25.36\t1\tr\tshould\tc\t-\tf\ts\tno\topen\n",
            "2026-10-18\t25.37\t1\tr\tnit\tc\t-\tf\ts\tno\topen, known limit\n",
            "2026-10-18\t25.37\t1\tr\tnit\tc\t-\tf\ts\tno\tfixed later\n",
        ]
        self.plan_findings(header + "".join(rows))
        findings = dashboard.refresh(self.env)["findings"]
        self.assertEqual(findings["open"], 5)
        self.assertEqual(findings["by_severity"], {"should": 3, "nit": 2})
        self.assertEqual(findings["by_step"], {
            "25.35": {"should": 2}, "25.36": {"nit": 1, "should": 1},
            "25.37": {"nit": 1}})

    def test_the_word_open_is_an_open_finding(self):
        self.plan_findings(FINDINGS_HEADER + "".join([
            finding("25.1", "r", "should", "open"),
            finding("25.1", "r", "should", ""),
            finding("25.1", "r", "should", "fixed/merged"),
            finding("25.1", "r", "blocker", "moot: step cancelled"),
        ]))
        findings = dashboard.refresh(self.env)["findings"]
        self.assertEqual(findings["open"], 2)
        self.assertEqual(findings["by_severity"], {"should": 2})

    def test_a_review_with_a_short_row_is_refused(self):
        self.plan_findings(FINDINGS_HEADER)
        self.write(os.path.join(self.main_repo, "docs", "plan",
                                "review-findings", "25.1", "r-1.tsv"),
                   "a\tb\n")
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
        return {i["id"]: i for i in base.parse_queue(self.TEXT)["items"]}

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
        notes = base.parse_queue(self.TEXT)["notes"]
        self.assertTrue(any("1 of 6" in n and "unmarked" in n for n in notes),
                        notes)

    def test_the_recorded_readme_excerpt(self):
        got = base.parse_queue(read_fixture("plan_readme_excerpt.md"))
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


class StepTitlesTest(unittest.TestCase):
    """russ, 2026-10-23: a step number alone means nothing; say what it is."""

    TITLES = {
        "25.63": "25.63 Type chain gate (russ, 2026-10-19)",
        "25.73": "25.73 Lane setup (orchestrator)",
        "25.72": "25.72 Quota reading (russ)",
        "25.74": "25.74 Readlink sizing (russ)",
        "25.83": "25.83 Foreman orchestrator mode (russ)",
        "25.10a": "25.10a Names (russ)",
        "25.10b": "25.10b Handles (russ)",
        "25.27": "25.27 Macros (russ)",
        "25.27a": "25.27a Covering macros (russ)",
    }

    def label(self, ref):
        return dashboard.step_label(self.TITLES, ref)

    def test_the_title_is_the_heading_without_number_and_attribution(self):
        self.assertEqual(
            dashboard.heading_title("25.63 Type chain gate (russ, 2026-10-19)"),
            "Type chain gate")
        self.assertEqual(
            dashboard.heading_title("25.5 Fix (the x) thing (russ: \"a (b)\")"),
            "Fix (the x) thing")
        self.assertEqual(dashboard.heading_title("25.5 Bare"), "Bare")

    def test_a_plain_step_shows_its_number_and_title(self):
        self.assertEqual(self.label("25.63"),
                         ("25.63 Type chain gate", self.TITLES["25.63"]))

    def test_a_slice_uses_its_parents_title_plus_the_slice(self):
        self.assertEqual(self.label("25.83 S2")[0],
                         "25.83 S2 Foreman orchestrator mode")
        self.assertEqual(self.label("25.73a")[0], "25.73a Lane setup")
        self.assertEqual(self.label("25.73a")[1], self.TITLES["25.73"])
        self.assertEqual(self.label("25.27-0")[0], "25.27-0 Macros")

    def test_a_slice_with_its_own_heading_uses_it(self):
        self.assertEqual(self.label("25.27a")[0], "25.27a Covering macros")

    def test_a_step_with_no_heading_says_so(self):
        self.assertEqual(self.label("99.9"), ("99.9 (no plan entry)", ""))
        self.assertEqual(self.label("26.46-r3")[0],
                         "26.46-r3 (no plan entry)")

    def test_what_is_not_a_step_is_left_alone(self):
        self.assertEqual(self.label("main"), ("main", ""))
        self.assertEqual(self.label("detached"), ("detached", ""))
        self.assertEqual(self.label(""), ("", ""))

    def test_a_long_title_is_cut_at_a_word_with_an_ellipsis(self):
        long = ("25.1 " + "alpha beta gamma delta epsilon zeta eta theta "
                "iota kappa lambda mu (russ)")
        label, full = dashboard.step_label({"25.1": long}, "25.1")
        self.assertEqual(full, long)
        title = label[len("25.1 "):]
        self.assertTrue(title.endswith("…"), title)
        self.assertLessEqual(len(title), 60)
        self.assertGreater(len(title), 45)
        words = title[:-1].split(" ")
        self.assertTrue(all(w in long.split(" ") for w in words), words)

    def test_a_short_title_is_not_cut(self):
        self.assertEqual(dashboard.cut_title("x" * 60), "x" * 60)
        self.assertEqual(len(dashboard.cut_title("x" * 80)), 60)
        self.assertTrue(dashboard.cut_title("x" * 80).endswith("…"))

    def steps(self, text):
        return base.entry_steps(text)

    def test_one_step_with_its_status_in_parentheses(self):
        self.assertEqual(self.steps("25.63 (done 2026-10-19, 25.64)"),
                         ["25.63"])

    def test_an_and_group_lists_each_member(self):
        self.assertEqual(self.steps("25.48 and 25.49 items 2-4 (done)"),
                         ["25.48", "25.49"])
        self.assertEqual(self.steps("17.2f and 17.2g"), ["17.2f", "17.2g"])

    def test_a_number_range_lists_each_member(self):
        self.assertEqual(self.steps("25.72 to 25.74"),
                         ["25.72", "25.73", "25.74"])

    def test_a_letter_range_lists_each_member(self):
        self.assertEqual(self.steps("25.27-0 and 25.27a to d (C++ only)"),
                         ["25.27-0", "25.27a", "25.27b", "25.27c", "25.27d"])

    def test_a_slash_group_lists_each_member(self):
        self.assertEqual(self.steps("25.10a/b/c"),
                         ["25.10a", "25.10b", "25.10c"])

    def test_numbers_inside_parentheses_are_not_members(self):
        self.assertEqual(
            self.steps("25.67 (after 25.63 and 25.64; clerk batch 56)"),
            ["25.67"])

    def test_text_with_no_step_has_no_members(self):
        self.assertEqual(self.steps("the shell ports (boot.sh first)"), [])
        self.assertEqual(self.steps("16"), [])

    def test_a_slice_with_a_space_is_one_member(self):
        self.assertEqual(self.steps("25.83 S2 and 25.73a"),
                         ["25.83 S2", "25.73a"])


class CollectTitlesTest(Fixture):

    def phases(self, root):
        return os.path.join(root, "docs", "plan", "phases")

    def test_titles_come_from_main_and_the_lanes_own_plan(self):
        lane3 = self.make_lane(self.new_lanes, 3, "step-25.101")
        self.git_answers(lane3, ahead="1\n")
        self.write(os.path.join(self.phases(self.main_repo), "25.md"),
                   "## 25.94 Mission Control (russ)\n")
        self.write(os.path.join(self.phases(lane3), "25.md"),
                   "## 25.94 Mission Control (russ)\n"
                   "## 25.101 the dashboard names its steps (russ)\n")
        titles = dashboard.refresh(self.env)["titles"]
        self.assertEqual(titles["25.94"], "25.94 Mission Control (russ)")
        self.assertEqual(titles["25.101"],
                         "25.101 the dashboard names its steps (russ)")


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


class RealGitLaneCountTest(Fixture):
    """The count against real repositories: main is only read."""

    def git(self, repo, *args):
        env = {"PATH": os.environ["PATH"], "HOME": self.root,
               "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@x",
               "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@x",
               "GIT_CONFIG_GLOBAL": "/dev/null",
               "GIT_CONFIG_SYSTEM": "/dev/null"}
        return subprocess.run(["git", "-C", repo, *args], check=True, env=env,
                              capture_output=True, text=True).stdout

    def main_state(self):
        """Everything of the main repository a fetch would change."""
        git_dir = os.path.join(self.main_repo, ".git")
        return (self.git(self.main_repo, "for-each-ref"),
                os.path.exists(os.path.join(git_dir, "FETCH_HEAD")),
                self.git(self.main_repo, "count-objects", "-v"))

    def test_a_lane_lacking_mains_newest_commit_is_counted_and_main_is_unchanged(
            self):
        self.git(self.main_repo, "init", "-q", "-b", "main")
        self.git(self.main_repo, "commit", "-q", "--allow-empty", "-m", "a")
        lane = os.path.join(self.root, "real-lane")
        subprocess.run(["git", "clone", "-q", self.main_repo, lane],
                       check=True, capture_output=True)
        self.git(lane, "config", "user.name", "t")
        self.git(lane, "config", "user.email", "t@x")
        self.git(lane, "commit", "-q", "--allow-empty", "-m", "25.1: lane")
        # main moves on: the lane lacks its newest commit.
        self.git(self.main_repo, "commit", "-q", "--allow-empty", "-m", "b")
        before = self.main_state()
        e = self.env
        e.runner = subprocess.run
        self.assertEqual(dashboard.count_ahead(e, lane), (1, None))
        self.assertEqual(dashboard.squash_merged(e, lane), False)
        self.assertEqual(self.main_state(), before)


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
                    "milestones", "servers", "ledger", "chains", "fit",
                    "cost"):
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

    def test_nothing_is_retried(self):
        self.write(self.pools_path, "this is [not toml")
        self.runner.on(("rev-list", "--count"), "", returncode=1,
                       stderr="boom")
        dashboard.refresh(self.env)
        rev_lists = [c for c in self.runner.calls
                     if c[:1] == ["git"] and "origin/main..main" in c]
        self.assertEqual(len(rev_lists), 1)


class CreditTest(Fixture):

    def setUp(self):
        super().setUp()
        self.write(self.pools_path, pool_toml(
            credit(), lane_roots=[self.new_lanes]))

    def stats(self, anthropic, since="2026-10-22T02:52:25Z"):
        self.runner.on(STATS_CMD, stats([
            ("anthropic", "claude-opus-5-5", anthropic - 20.5),
            ("anthropic", "claude-sonnet-5-5", 20.5),
            ("google", "gemini-4-argon", 9)], since))

    def credit(self, state=None):
        return self.pool(state or dashboard.refresh(self.env),
                         "Anthropic credit")

    def test_the_providers_models_are_summed_and_others_left_out(self):
        self.stats(120.5)
        pool = self.credit()
        self.assertAlmostEqual(pool["used_usd"], 120.5)
        self.assertAlmostEqual(pool["used_pct"], 120.5 / 195 * 100)
        self.assertEqual(pool["status"], "ok")
        self.assertEqual(pool["resets"], "2026-11-07T00:00:00Z")
        self.assertEqual(pool["window_start"], "2026-10-07T00:00:00Z")
        self.assertEqual(pool["read_at"], NOW_ISO)
        self.assertIn("session/stats", pool["source"])

    def test_near_the_ceiling_and_over_it(self):
        self.stats(186)
        self.assertEqual(self.credit()["status"], "near")
        self.now = "2026-10-23T12:00:01Z"
        self.stats(195)
        self.assertEqual(self.credit()["status"], "exhausted")

    def test_a_standing_stop_pauses_the_pool_and_still_shows_the_spend(self):
        self.write(self.pools_path, pool_toml(
            credit(paused_until="2026-11-07T00:00:00Z")))
        self.stats(50)
        pool = self.credit()
        self.assertEqual(pool["status"], "paused")
        self.assertAlmostEqual(pool["used_usd"], 50)
        self.assertIn("2026-11-07", pool["note"])

    def test_a_stop_in_the_past_no_longer_pauses(self):
        self.write(self.pools_path, pool_toml(
            credit(paused_until="2026-10-20T00:00:00Z")))
        self.stats(50)
        self.assertEqual(self.credit()["status"], "ok")

    def test_the_reset_passing_ends_the_period(self):
        self.now = "2026-11-08T00:00:00Z"
        self.stats(50)
        self.assertEqual(self.credit()["status"], "reset passed")

    def test_the_recorded_stop_anchors_the_spend(self):
        # The stats begin at 2026-10-22T02:52Z and a session's cost is for
        # its whole life, so the stats cannot be cut at the stop; the spend is
        # the recorded figure plus what grew after the first reading past it.
        self.write(self.pools_path, pool_toml(credit(
            stop_usd=188.29, stop_at="2026-10-22T08:30:00Z",
            paused_until="2026-11-07T00:00:00Z")))
        self.stats(294.77)
        first = self.credit()
        self.assertAlmostEqual(first["used_usd"], 188.29)
        self.now = "2026-10-23T14:00:00Z"
        self.stats(300.77)
        second = self.credit()
        self.assertAlmostEqual(second["used_usd"], 194.29)

    def test_the_note_says_how_the_stats_reconcile_with_the_stop(self):
        self.write(self.pools_path, pool_toml(credit(
            stop_usd=188.29, stop_at="2026-10-22T08:30:00Z")))
        self.stats(294.77)
        note = self.credit()["note"]
        self.assertIn("188.29", note)
        self.assertIn("recorded", note)
        self.assertIn("294.77", note)
        self.assertIn("2026-10-22T02:52:25Z", note)

    def test_readings_are_kept_once_each_in_the_history(self):
        self.stats(100)
        self.credit()
        self.credit()
        with open(os.path.join(self.dash, "credit_history.json"),
                  encoding="utf-8") as f:
            history = json.load(f)
        self.assertEqual(len(history), 1)
        self.assertEqual(history[0]["provider"], "anthropic")
        self.assertAlmostEqual(history[0]["cost"], 100)
        self.assertEqual(history[0]["when"], NOW_ISO)
        self.assertEqual(history[0]["from"], "2026-10-22T02:52:25Z")

    def test_a_new_period_counts_from_the_last_reading_before_it(self):
        pool = credit(period_start="2026-11-07T00:00:00Z",
                      period_end="2026-12-07T00:00:00Z")
        readings = [
            {"when": "2026-11-01T00:00:00Z", "cost": 250.0,
             "from": "2026-10-22T02:52:25Z"},
            {"when": "2026-11-06T23:00:00Z", "cost": 280.0,
             "from": "2026-10-22T02:52:25Z"},
            {"when": "2026-11-09T00:00:00Z", "cost": 291.5,
             "from": "2026-10-22T02:52:25Z"}]
        spend, _ = dashboard.credit_spend(readings, pool)
        self.assertAlmostEqual(spend, 11.5)

    def test_a_window_that_began_inside_the_period_counts_from_zero(self):
        readings = [{"when": "2026-10-23T00:00:00Z", "cost": 40.0,
                     "from": "2026-10-22T02:52:25Z"}]
        spend, _ = dashboard.credit_spend(readings, credit())
        self.assertAlmostEqual(spend, 40.0)

    def test_an_older_window_counts_from_its_first_reading_in_the_period(
            self):
        readings = [{"when": "2026-11-09T00:00:00Z", "cost": 300.0,
                     "from": "2026-10-22T02:52:25Z"},
                    {"when": "2026-11-10T00:00:00Z", "cost": 310.0,
                     "from": "2026-10-22T02:52:25Z"}]
        pool = credit(period_start="2026-11-07T00:00:00Z",
                      period_end="2026-12-07T00:00:00Z")
        spend, note = dashboard.credit_spend(readings, pool)
        self.assertAlmostEqual(spend, 10.0)
        self.assertIn("2026-11-09", note)

    def test_a_restarted_stats_window_adds_to_the_spend_before_it(self):
        old = "2026-10-10T00:00:00Z"
        new = "2026-10-20T00:00:00Z"
        readings = [
            {"when": "2026-10-12T00:00:00Z", "cost": 60.0, "from": old},
            {"when": "2026-10-19T00:00:00Z", "cost": 100.0, "from": old},
            {"when": "2026-10-21T00:00:00Z", "cost": 5.0, "from": new}]
        spend, _ = dashboard.credit_spend(readings, credit())
        self.assertAlmostEqual(spend, 105.0)

    def test_history_before_the_baseline_is_dropped(self):
        old = [{"provider": "anthropic", "when": "2026-09-01T00:00:00Z",
                "cost": 10.0, "from": "2026-08-01T00:00:00Z"},
               {"provider": "anthropic", "when": "2026-10-01T00:00:00Z",
                "cost": 20.0, "from": "2026-08-01T00:00:00Z"},
               {"provider": "anthropic", "when": "2026-10-10T00:00:00Z",
                "cost": 30.0, "from": "2026-08-01T00:00:00Z"}]
        self.write(os.path.join(self.dash, "credit_history.json"),
                   json.dumps(old))
        self.stats(50)
        self.credit()
        with open(os.path.join(self.dash, "credit_history.json"),
                  encoding="utf-8") as f:
            whens = [r["when"] for r in json.load(f)]
        # The newest reading at or before the period start is the baseline of
        # the old window, whose newest reading (10-10) also counts: the stats
        # restarted since (the new reading is of another window).
        self.assertEqual(whens, ["2026-10-01T00:00:00Z",
                                 "2026-10-10T00:00:00Z", NOW_ISO])

    def history(self):
        with open(os.path.join(self.dash, "credit_history.json"),
                  encoding="utf-8") as f:
            return [(r["when"], r["cost"]) for r in json.load(f)]

    def test_the_history_does_not_grow_with_each_refresh(self):
        for minute in range(1, 6):
            self.now = "2026-10-23T12:%02d:00Z" % minute
            self.stats(100 + minute)
            self.credit()
        # The window began inside the period, so only the newest reading is
        # needed.
        self.assertEqual(self.history(), [("2026-10-23T12:05:00Z", 105.0)])

    def test_an_anchored_history_keeps_the_first_reading_past_the_stop(self):
        self.write(self.pools_path, pool_toml(credit(
            stop_usd=188.29, stop_at="2026-10-22T08:30:00Z")))
        for minute in range(1, 6):
            self.now = "2026-10-23T12:%02d:00Z" % minute
            self.stats(100 + minute)
            self.credit()
        self.assertEqual(self.history(), [("2026-10-23T12:01:00Z", 101.0),
                                          ("2026-10-23T12:05:00Z", 105.0)])
        self.assertAlmostEqual(self.credit()["used_usd"], 188.29 + 4)

    def test_each_windows_newest_reading_is_kept(self):
        old = "2026-10-10T00:00:00Z"
        self.write(os.path.join(self.dash, "credit_history.json"), json.dumps([
            {"provider": "anthropic", "when": "2026-10-12T00:00:00Z",
             "cost": 60.0, "from": old},
            {"provider": "anthropic", "when": "2026-10-19T00:00:00Z",
             "cost": 100.0, "from": old}]))
        self.stats(5, since="2026-10-20T00:00:00Z")
        self.assertAlmostEqual(self.credit()["used_usd"], 105.0)
        self.assertEqual(self.history(), [("2026-10-19T00:00:00Z", 100.0),
                                          (NOW_ISO, 5.0)])

    def test_failing_stats_leave_the_pool_unread_and_say_why(self):
        self.runner.on(STATS_CMD, "", returncode=1, stderr="no service")
        state = dashboard.refresh(self.env)
        self.assertEqual(self.credit(state)["status"], "no reading")
        self.assertTrue(any("no service" in e for e in state["errors"]),
                        state["errors"])

    def test_stats_without_the_expected_shape_are_reported(self):
        self.runner.on(STATS_CMD, '{"data": {"models": []}}')
        state = dashboard.refresh(self.env)
        self.assertEqual(self.credit(state)["status"], "no reading")
        self.assertTrue(any(e.startswith("pools:") for e in state["errors"]),
                        state["errors"])

    def test_the_stats_are_asked_for_once_however_many_credit_pools(self):
        self.write(self.pools_path, pool_toml(
            credit(), credit(name="Google credit", provider="google")))
        self.stats(10)
        dashboard.refresh(self.env)
        asked = [c for c in self.runner.calls if "session/stats" in c[-1]]
        self.assertEqual(len(asked), 1)

    def test_no_key_is_passed_or_read(self):
        self.stats(10)
        dashboard.refresh(self.env)
        for call in self.runner.calls:
            self.assertNotIn("-H", call)
            self.assertNotIn("--header", call)


class DeepseekPoolTest(Fixture):

    def setUp(self):
        super().setUp()
        self.write(self.pools_path, pool_toml(
            deepseek_pool(), lane_roots=[self.new_lanes]))

    def balance(self, balance=50.0):
        return lambda: dict(balance=balance,
                            balance_source='deepseek /user/balance')

    def refresh(self, env=None, **changes):
        env = dataclasses.replace(env or self.env, **changes)
        return dashboard.refresh(env)

    def test_a_pool_loads_with_only_its_provider(self):
        pool = dashboard.load_pools(self.pools_path)["pools"][0]
        self.assertEqual(pool["provider"], "deepseek")
        for bad in (dict(provider=""), dict(kind="weekly")):
            self.write(self.pools_path, pool_toml(deepseek_pool(**bad)))
            with self.assertRaises(ValueError, msg=bad):
                dashboard.load_pools(self.pools_path)
        pool = deepseek_pool()
        del pool["provider"]
        self.write(self.pools_path, pool_toml(pool))
        with self.assertRaises(ValueError):
            dashboard.load_pools(self.pools_path)

    def test_a_live_reading_gives_the_balance_and_no_stats_call(self):
        state = self.refresh(deepseek_meter=self.balance(49.25),
                             read_meters=True)
        pool = self.pool(state, "DeepSeek credit")
        self.assertEqual(pool["status"], "ok")
        self.assertEqual(pool["unit"], "$")
        self.assertAlmostEqual(pool["balance_usd"], 49.25)
        self.assertIsNone(pool["used_usd"])
        self.assertEqual(pool["read_at"], NOW_ISO)
        self.assertEqual(pool["provider"], "deepseek")
        self.assertIn("user/balance", pool["source"])
        self.assertFalse([c for c in self.runner.calls
                          if "session/stats" in c[-1]])

    def test_an_empty_balance_is_exhausted(self):
        state = self.refresh(deepseek_meter=self.balance(0.0))
        self.assertEqual(self.pool(state, "DeepSeek credit")["status"],
                         "exhausted")

    def test_a_standing_mark_pauses_the_pool(self):
        self.write(self.avail, json.dumps({"marks": {"deepseek": {
            "until": None, "reason": "DeepSeek balance $1.00 is short"}}}))
        # A mark with no end is until cleared; the pool cannot be spent.
        state = self.refresh(deepseek_meter=self.balance(1.0))
        pool = self.pool(state, "DeepSeek credit")
        self.assertEqual(pool["status"], "paused")
        self.assertIn("short", pool["note"])
        self.assertAlmostEqual(pool["balance_usd"], 1.0)

    def test_without_a_reading_the_pool_says_so(self):
        state = self.refresh()
        pool = self.pool(state, "DeepSeek credit")
        self.assertEqual(pool["status"], "no reading")
        self.assertIsNone(pool["balance_usd"])

    def test_a_normal_refresh_uses_the_newest_foreman_snapshot(self):
        self.write(os.path.join(self.runs, "job", "deepseek.json"),
                   json.dumps(dict(balance=47.5, read_at=NOW_ISO,
                                   balance_source="deepseek /user/balance")))
        state = self.refresh()
        pool = self.pool(state, "DeepSeek credit")
        self.assertEqual(pool["status"], "ok")
        self.assertAlmostEqual(pool["balance_usd"], 47.5)
        self.assertEqual(pool["read_at"], NOW_ISO)

    def test_a_failed_read_shows_no_balance_and_never_the_secret(self):
        def broken():
            raise ValueError("SECRET")
        state = self.refresh(deepseek_meter=broken)
        pool = self.pool(state, "DeepSeek credit")
        self.assertEqual(pool["status"], "no reading")
        self.assertNotIn("SECRET", str(state["errors"]))
        self.assertTrue(any("DeepSeek" in e for e in state["errors"]),
                        state["errors"])

    def test_the_text_and_html_views_show_the_balance(self):
        state = self.refresh(deepseek_meter=self.balance(49.25))
        text = "\n".join(dashboard.pool_lines(
            state, dashboard.now_of(self.env), UTC, credit=True))
        self.assertIn("balance $49.25", text)
        html = "".join(" ".join(r) for r in dashboard.h_pool_rows(
            state, dashboard.now_of(self.env), UTC, credit=True))
        self.assertIn("balance $49.25", html)

    def test_the_example_config_has_the_deepseek_credit(self):
        config = dashboard.load_pools(
            os.path.join(TESTDATA, "pools.example.toml"))
        pools = {p["name"]: p for p in config["pools"]}
        self.assertEqual(pools["DeepSeek credit"]["meter"],
                         "deepseek_balance")


class LoadCreditPoolsTest(Fixture):

    def load(self, **extra):
        self.write(self.pools_path, pool_toml(credit(**extra)))
        return dashboard.load_pools(self.pools_path)

    def test_a_credit_pool_loads(self):
        self.assertEqual(self.load()["pools"][0]["ceiling_usd"], 195)

    def test_a_credit_pool_needs_its_provider_ceiling_and_period(self):
        for key in ("provider", "ceiling_usd", "period_start", "period_end"):
            pool = credit()
            del pool[key]
            self.write(self.pools_path, pool_toml(pool))
            with self.assertRaises(ValueError, msg=key):
                dashboard.load_pools(self.pools_path)

    def test_only_a_credit_pool_reads_opencode_cost(self):
        self.write(self.pools_path, pool_toml(credit(kind="monthly")))
        with self.assertRaises(ValueError) as caught:
            dashboard.load_pools(self.pools_path)
        # A config written for the first slice says kind = "monthly".
        self.assertIn('kind = "credit"', str(caught.exception))

    def test_a_stop_needs_both_its_figure_and_its_time(self):
        for extra in (dict(stop_usd=188.29), dict(stop_at="2026-10-22T08:30Z")):
            self.write(self.pools_path, pool_toml(credit(**extra)))
            with self.assertRaises(ValueError):
                dashboard.load_pools(self.pools_path)

    def test_a_stop_outside_the_period_is_refused(self):
        self.write(self.pools_path, pool_toml(credit(
            stop_usd=1, stop_at="2026-09-01T00:00:00Z")))
        with self.assertRaises(ValueError):
            dashboard.load_pools(self.pools_path)

    def test_times_must_be_times_and_the_period_must_run_forward(self):
        for extra in (dict(period_start="soon"),
                      dict(paused_until="later"),
                      dict(period_end="2026-10-01T00:00:00Z")):
            self.write(self.pools_path, pool_toml(credit(**extra)))
            with self.assertRaises(ValueError, msg=extra):
                dashboard.load_pools(self.pools_path)

    def test_the_example_config_has_the_paid_credit(self):
        config = dashboard.load_pools(
            os.path.join(TESTDATA, "pools.example.toml"))
        pools = {p["name"]: p for p in config["pools"]}
        self.assertEqual(pools["Anthropic credit"]["kind"], "credit")

    def test_servers_default_to_the_three_and_the_config_overrides(self):
        self.assertEqual(self.load()["servers"],
                         ["yubaba", "totoro", "nvidia"])
        self.write(self.pools_path, 'servers = ["a"]\n' + pool_toml(credit()))
        self.assertEqual(dashboard.load_pools(self.pools_path)["servers"],
                         ["a"])


class ServersTest(Fixture):

    def servers(self, *sessions, state=None):
        self.opencode_sessions(*sessions)
        state = dashboard.refresh(self.env)
        return {s["name"]: s for s in state["servers"]}

    def test_an_open_recent_session_makes_its_server_busy(self):
        got = self.servers(
            session("yubaba", 2 * HOUR, 60),
            session("yubaba", 600, 30))
        yubaba = got["yubaba"]
        self.assertTrue(yubaba["busy"])
        self.assertEqual(yubaba["sessions_in_flight"], 2)
        self.assertEqual(yubaba["since"], iso(2 * HOUR))
        self.assertEqual(yubaba["read_at"], NOW_ISO)

    def test_a_server_whose_sessions_all_ended_is_idle_since_the_last(self):
        got = self.servers(
            session("totoro", HOUR, 600, outcome="succeeded"),
            session("totoro", 2 * HOUR, 3 * HOUR, outcome="failed"))
        totoro = got["totoro"]
        self.assertFalse(totoro["busy"])
        self.assertEqual(totoro["since"], iso(600))
        self.assertEqual(totoro["sessions_in_flight"], 0)

    def test_an_open_session_silent_for_long_is_not_busy_but_is_counted(self):
        got = self.servers(session("nvidia", 5 * HOUR, 2 * HOUR))
        nvidia = got["nvidia"]
        self.assertFalse(nvidia["busy"])
        self.assertEqual(nvidia["stale_open"], 1)

    def test_a_server_the_page_never_mentions_is_idle_since_unknown(self):
        got = self.servers(session("yubaba", HOUR, 60))
        self.assertFalse(got["totoro"]["busy"])
        self.assertIsNone(got["totoro"]["since"])

    def test_other_providers_do_not_count(self):
        got = self.servers(session("opencode", HOUR, 60))
        self.assertFalse(got["yubaba"]["busy"])

    def test_subagent_sessions_count_as_the_servers_work(self):
        got = self.servers(session("yubaba", HOUR, 60, parent="ses_p"))
        self.assertTrue(got["yubaba"]["busy"])

    def test_the_configured_servers_are_the_ones_listed(self):
        self.write(self.pools_path, 'servers = ["yubaba"]\n' + pool_toml(
            weekly()))
        got = self.servers(session("yubaba", HOUR, 60))
        self.assertEqual(list(got), ["yubaba"])

    def test_when_the_sessions_cannot_be_read_the_section_is_stale(self):
        self.opencode_sessions(session("yubaba", HOUR, 60))
        dashboard.refresh(self.env)
        self.runner.on(("opencode", "api", "get", "/api/session"), "",
                       returncode=1, stderr="down")
        state = dashboard.refresh(self.env)
        self.assertIn("servers", state["stale"])
        self.assertTrue(any(e.startswith("servers:") for e in state["errors"]),
                        state["errors"])
        self.assertTrue(state["servers"][0]["busy"])

    def test_the_session_list_still_serves_the_lanes(self):
        self.opencode_sessions(
            session("yubaba", HOUR, 60, parent="ses_p",
                    location={"directory": "/tmp"}, agent="dcfs-mechanical"))
        state = dashboard.refresh(self.env)
        self.assertEqual(state["opencode"][0]["agent"], "dcfs-mechanical")


def liveness_doc(checked_at=NOW_ISO, foremen=None, pools=None,
                 escalations=None):
    if foremen is None:
        foremen = [
            {"name": "foreman-11", "state": "alive", "note": "lane-14"},
            {"name": "foreman-7", "state": "quiet", "note": ""},
        ]
    if pools is None:
        pools = [
            {"name": "Claude week", "used_pct": 40, "plan": "on",
             "note": ""},
            {"name": "Gemini week", "used_pct": 90, "plan": "off",
             "note": "paused for the day"},
        ]
    if escalations is None:
        escalations = ["foreman-7 has been quiet for 6 h"]
    return {"checked_at": checked_at, "foremen": foremen,
            "pools": pools, "escalations": escalations}


class LivenessTest(Fixture):

    def write_liveness(self, doc):
        return self.write(os.path.join(self.dash, "liveness.json"),
                          json.dumps(doc))

    def render(self, doc):
        state = sample_state()
        state["liveness"] = doc
        return dashboard.render_html(state, UTC)

    def liveness_panel(self, page):
        start = page.index("<h2>Liveness")
        return page[start:page.index("</article>", start)]

    def test_refresh_collects_liveness(self):
        doc = liveness_doc()
        self.write_liveness(doc)
        self.assertEqual(dashboard.refresh(self.env)["liveness"], doc)

    def test_a_fresh_file_is_returned_as_parsed(self):
        doc = liveness_doc()
        self.write_liveness(doc)
        self.assertEqual(dashboard.collect_liveness(self.env, {}), doc)

    def test_a_missing_file_is_an_error(self):
        with self.assertRaises(dashboard.CollectorError) as ctx:
            dashboard.collect_liveness(self.env, {})
        self.assertIn("no liveness check has written liveness.json yet",
                      str(ctx.exception))

    def test_invalid_json_is_an_error(self):
        self.write(os.path.join(self.dash, "liveness.json"), "{ not json")
        with self.assertRaises(dashboard.CollectorError) as ctx:
            dashboard.collect_liveness(self.env, {})
        self.assertIn("not valid JSON", str(ctx.exception))

    def test_a_missing_checked_at_is_an_error(self):
        self.write_liveness({"foremen": []})
        with self.assertRaises(dashboard.CollectorError) as ctx:
            dashboard.collect_liveness(self.env, {})
        self.assertIn("checked_at", str(ctx.exception))

    def test_an_unknown_foreman_state_is_an_error(self):
        doc = liveness_doc(foremen=[
            {"name": "foreman-11", "state": "zombie", "note": ""}])
        self.write_liveness(doc)
        with self.assertRaises(dashboard.CollectorError) as ctx:
            dashboard.collect_liveness(self.env, {})
        self.assertIn("state", str(ctx.exception))

    def test_an_unknown_pool_plan_is_an_error(self):
        doc = liveness_doc(pools=[
            {"name": "Claude week", "used_pct": 40, "plan": "maybe",
             "note": ""}])
        self.write_liveness(doc)
        with self.assertRaises(dashboard.CollectorError) as ctx:
            dashboard.collect_liveness(self.env, {})
        self.assertIn("plan", str(ctx.exception))

    def test_a_pool_without_a_plan_is_accepted(self):
        doc = liveness_doc(pools=[
            {"name": "Claude Max week", "used_pct": 60, "note": ""}])
        self.write_liveness(doc)
        self.assertEqual(dashboard.collect_liveness(self.env, {}), doc)

    def test_a_pool_without_a_plan_or_a_reading_renders(self):
        panel = self.liveness_panel(self.render(liveness_doc(pools=[
            {"name": "Cloudflare daily", "note": "no reading"}])))
        self.assertIn("<td>Cloudflare daily</td><td></td><td></td>", panel)

    def test_a_pool_without_a_name_is_an_error(self):
        self.write_liveness(liveness_doc(pools=[{"used_pct": 60}]))
        with self.assertRaises(dashboard.CollectorError) as ctx:
            dashboard.collect_liveness(self.env, {})
        self.assertIn("name", str(ctx.exception))

    def test_a_foreman_without_a_name_is_an_error(self):
        self.write_liveness(liveness_doc(foremen=[{"state": "alive"}]))
        with self.assertRaises(dashboard.CollectorError) as ctx:
            dashboard.collect_liveness(self.env, {})
        self.assertIn("name", str(ctx.exception))

    def test_idle_and_stalled_are_foreman_states(self):
        doc = liveness_doc(foremen=[
            {"name": "Floyd", "state": "stalled", "escalate": False,
             "note": "step-a: MERGE recorded, not landed"},
            {"name": "Liskov", "state": "idle", "note": ""}])
        self.write_liveness(doc)
        got = dashboard.collect_liveness(self.env, {})
        self.assertEqual([f["state"] for f in got["foremen"]],
                         ["stalled", "idle"])

    def test_an_escalating_foreman_is_listed_as_an_escalation(self):
        doc = liveness_doc(escalations=[], foremen=[
            {"name": "Floyd", "state": "stalled", "escalate": True,
             "stalled_count": 2, "note": "step-a: MERGE, not landed"},
            {"name": "Liskov", "state": "stalled", "escalate": False,
             "stalled_count": 1, "note": ""}])
        self.write_liveness(doc)
        got = dashboard.collect_liveness(self.env, {})
        self.assertEqual(len(got["escalations"]), 1)
        self.assertIn("Floyd", got["escalations"][0])
        self.assertIn("step-a: MERGE, not landed", got["escalations"][0])

    def test_an_escalation_already_listed_is_not_doubled(self):
        doc = liveness_doc(foremen=[
            {"name": "Floyd", "state": "stalled", "escalate": True,
             "stalled_count": 2, "note": "n"}],
            escalations=["Floyd stalled at 2 checks: n"])
        self.write_liveness(doc)
        got = dashboard.collect_liveness(self.env, {})
        self.assertEqual(got["escalations"],
                         ["Floyd stalled at 2 checks: n"])

    def test_an_escalate_that_is_no_boolean_is_an_error(self):
        self.write_liveness(liveness_doc(foremen=[
            {"name": "Floyd", "state": "stalled", "escalate": "yes"}]))
        with self.assertRaises(dashboard.CollectorError) as ctx:
            dashboard.collect_liveness(self.env, {})
        self.assertIn("escalate", str(ctx.exception))

    def test_a_refresh_over_a_planless_pool_is_fresh_not_stale(self):
        doc = liveness_doc(pools=[
            {"name": "Claude Max week", "used_pct": 60, "note": ""}])
        self.write_liveness(doc)
        state = dashboard.refresh(self.env)
        self.assertEqual(state["liveness"], doc)
        self.assertNotIn("liveness", state.get("stale", []))

    def test_a_check_with_a_pst_offset_is_aged_by_the_instant(self):
        when = (NOW - datetime.timedelta(hours=1)).astimezone(
            datetime.timezone(datetime.timedelta(hours=-8)))
        panel = self.liveness_panel(
            self.render(liveness_doc(checked_at=when.isoformat())))
        self.assertNotIn("STALE", panel)

    def test_a_fresh_check_renders_last_check_and_all_three_tables(self):
        panel = self.liveness_panel(self.render(liveness_doc()))
        self.assertIn("last check", panel)
        self.assertEqual(panel.count("<table>"), 3)
        self.assertIn("foreman-11", panel)
        self.assertIn("Claude week", panel)
        self.assertIn("foreman-7 has been quiet for 6 h", panel)
        for cell in ("alive", "quiet", "40%", "90%", "on", "off",
                     "paused for the day", "lane-14"):
            self.assertIn(cell, panel)

    def test_a_non_object_document_is_an_error(self):
        self.write(os.path.join(self.dash, "liveness.json"), "[]")
        with self.assertRaises(dashboard.CollectorError) as ctx:
            dashboard.collect_liveness(self.env, {})
        self.assertIn("not an object", str(ctx.exception))

    def test_an_unparsable_checked_at_is_an_error(self):
        self.write_liveness(liveness_doc(checked_at="yesterday"))
        with self.assertRaises(dashboard.CollectorError) as ctx:
            dashboard.collect_liveness(self.env, {})
        self.assertIn("checked_at", str(ctx.exception))

    def test_a_check_older_than_three_hours_is_stale(self):
        panel = self.liveness_panel(
            self.render(liveness_doc(checked_at=iso(4 * HOUR))))
        self.assertIn("STALE", panel)

    def test_a_check_exactly_three_hours_old_is_not_stale(self):
        panel = self.liveness_panel(
            self.render(liveness_doc(checked_at=iso(3 * HOUR))))
        self.assertNotIn("STALE", panel)

    def work_state(self):
        state = sample_state()
        state["titles"] = {"25.94": "25.94 Quota burn panel"}
        row = dict(state["followups"]["open"][0], id="F419",
                   what="Licence sweep of the vendored trees")
        state["followups"]["open"].append(row)
        state["lanes"] = [
            {"lane": "lane-9", "branch": "step-25.94a", "step": "25.94a",
             "state": "working", "workers": [
                 {"kind": "foreman", "step": "25.94a", "backend": "opencode",
                  "model": "yubaba/qwen3.8-27b#medium",
                  "started": iso(5 * HOUR)}]},
            {"lane": "lane-3", "branch": "gpl", "step": "gpl",
             "state": "working", "workers": [
                 {"kind": "agy", "label": "agy", "model": "gemini-flash",
                  "effort": "high"},
                {"kind": "opencode", "agent": "build", "provider": "yubaba",
                  "model": "qwen", "variant": "", "updated": iso(60),
                  "title": "t"},
                {"kind": "foreman", "step": "F501", "backend": "claude",
                  "model": "opus", "started": None},
                 {"kind": "foreman", "step": "F419.lic",
                  "backend": "claude", "model": "sonnet",
                  "started": iso(90 * 60)}]},
            {"lane": "lane-5", "branch": "old", "step": "old",
             "state": "idle", "workers": []}]
        return state

    def work_panel(self, lanes):
        state = self.work_state()
        state["liveness"] = liveness_doc(foremen=[
            {"name": "Hopper", "state": "moving", "lanes": lanes,
             "note": "prose"}])
        return self.liveness_panel(dashboard.render_html(state, UTC))

    def test_a_foreman_row_names_the_step_title_run_and_age_from_data(self):
        panel = self.work_panel(["lane-9"])
        for text in ("25.94a", "Quota burn panel", "opencode",
                     "yubaba/qwen3.8-27b#medium", "5h00m"):
            self.assertIn(text, panel)

    def test_a_followup_step_takes_its_title_from_the_row(self):
        panel = self.work_panel(["lane-3"])
        self.assertIn("F419.lic", panel)
        self.assertIn("Licence sweep of the vendored trees", panel)
        self.assertIn("claude/sonnet", panel)

    def test_an_agy_worker_without_a_backend_is_named_by_its_model(self):
        panel = self.work_panel(["lane-3"])
        self.assertIn("agy gemini-flash", panel)
        self.assertIn("opencode yubaba/qwen", panel)
        self.assertIn("F501", panel)

    def test_an_idle_lane_says_no_live_run(self):
        self.assertIn("no live run", self.work_panel(["lane-5"]))

    def test_a_foreman_with_no_lane_keeps_its_note_only(self):
        panel = self.work_panel([])
        self.assertIn("prose", panel)
        self.assertNotIn("no live run", panel)

    def test_a_note_on_the_page_is_escaped(self):
        doc = liveness_doc(foremen=[
            {"name": "foreman-11", "state": "alive",
             "note": "<script>alert(1)</script>"}])
        panel = self.liveness_panel(self.render(doc))
        self.assertNotIn("<script>alert(1)</script>", panel)
        self.assertIn("&lt;script&gt;alert(1)&lt;/script&gt;", panel)

    def test_no_open_escalations_say_none(self):
        panel = self.liveness_panel(self.render(liveness_doc(escalations=[])))
        self.assertIn("(none)", panel)


def missing_tool(name):
    """What subprocess raises when `name` is on no directory of PATH."""
    return FileNotFoundError(2, "No such file or directory", name)


class RaisingRunner(Runner):
    """A Runner for which the given programs do not exist."""

    def __init__(self, *absent):
        super().__init__()
        self.absent = absent

    def __call__(self, cmd, **kwargs):
        if cmd[0] in self.absent:
            self.calls.append(list(cmd))
            self.kwargs.append(kwargs)
            raise missing_tool(cmd[0])
        return super().__call__(cmd, **kwargs)


class ToolsTest(Fixture):
    """The external tools are found by configured path, else on PATH."""

    def configure(self, tools, *pools):
        self.write(self.pools_path, pool_toml(
            *(pools or (weekly(),)), tools=tools,
            lane_roots=[self.new_lanes, self.old_lanes]))

    def fake_tool(self, name, script):
        path = os.path.join(self.root, "bin", name)
        self.write(path, "#!/bin/sh\n" + script)
        os.chmod(path, 0o755)
        return path

    def test_load_pools_reads_the_tool_paths_and_expands_home(self):
        self.configure({"opencode": "~/bin/opencode", "agy": "/opt/agy"})
        got = dashboard.load_pools(self.pools_path, "/home/u")["tools"]
        self.assertEqual(got, {"opencode": "/home/u/bin/opencode",
                               "agy": "/opt/agy"})

    def test_a_pools_file_without_tool_keys_has_none(self):
        self.assertEqual(
            dashboard.load_pools(self.pools_path)["tools"], {})

    def test_a_tool_path_that_is_not_a_string_is_refused(self):
        self.write(self.pools_path, "opencode = 3\n")
        with self.assertRaisesRegex(ValueError, "opencode"):
            dashboard.load_pools(self.pools_path)

    def test_a_configured_path_is_what_runs(self):
        self.configure({"opencode": "/opt/oc/opencode"})
        self.runner.on(("/opt/oc/opencode", "api", "get", "/api/session"),
                       json.dumps({"data": []}))
        state = dashboard.refresh(self.env)
        self.assertNotIn("opencode", state["stale"])
        self.assertIn(["/opt/oc/opencode", "api", "get", "/api/session"],
                      self.runner.calls)
        self.assertFalse([c for c in self.runner.calls
                          if c[0] == "opencode"], self.runner.calls)

    def test_an_unconfigured_tool_is_looked_up_by_name(self):
        self.opencode_sessions()
        dashboard.refresh(self.env)
        self.assertIn(["opencode", "api", "get", "/api/session"],
                      self.runner.calls)

    def test_the_configured_git_and_agy_are_what_runs(self):
        self.configure({"git": "/opt/git", "agy": "/opt/agy"})
        self.runner.on(("/opt/agy", "-p", "/usage"),
                       read_fixture("agy_usage.txt"))
        dashboard.refresh(self.env, read_meters=True)
        self.assertIn(["/opt/agy", "-p", "/usage"], self.runner.calls)
        self.assertTrue([c for c in self.runner.calls if c[0] == "/opt/git"])
        self.assertFalse([c for c in self.runner.calls
                          if c[0] in ("git", "agy")], self.runner.calls)

    def test_the_usage_reader_is_told_where_claude_is(self):
        self.configure({"claude": "/opt/claude"})
        dashboard.refresh(self.env, read_meters=True)
        reads = [c for c in self.runner.calls
                 if "tools/agents/claude_usage.py" in c]
        self.assertEqual(reads, [[
            "python3", "-I", "tools/agents/claude_usage.py",
            "--claude", "/opt/claude"]])

    def test_a_missing_tool_is_named_once_with_the_fix(self):
        self.runner = RaisingRunner("opencode")
        self.configure({}, weekly(), credit())
        state = dashboard.refresh(self.env)
        named = [e for e in state["errors"] if "opencode" in e]
        self.assertEqual(len(named), 1, state["errors"])
        self.assertIn('looked up as "opencode"', named[0])
        self.assertIn('set `opencode = "/path"` in pools.toml, or put it on '
                      'PATH', named[0])
        self.assertNotIn("Errno", named[0])
        self.assertIn("opencode", state["stale"])
        self.assertIn("servers", state["stale"])

    def test_a_configured_path_that_is_missing_says_what_it_tried(self):
        self.runner = RaisingRunner("/opt/oc/opencode")
        self.configure({"opencode": "/opt/oc/opencode"})
        state = dashboard.refresh(self.env)
        named = [e for e in state["errors"] if "opencode" in e]
        self.assertEqual(len(named), 1, state["errors"])
        self.assertIn('looked up as "/opt/oc/opencode"', named[0])

    def test_a_missing_tool_is_reported_again_by_the_next_refresh(self):
        self.runner = RaisingRunner("opencode")
        dashboard.refresh(self.env)
        state = dashboard.refresh(self.env)
        self.assertEqual(len([e for e in state["errors"]
                              if "opencode" in e]), 1, state["errors"])

    def test_a_tool_whose_interpreter_is_missing_is_not_called_missing(self):
        # exec reports ENOENT for the program when its #! interpreter is
        # missing; the program was found, so setting its path is no fix.
        opencode = self.fake_tool("opencode", "")
        self.write(opencode, "#!/nonexistent/interpreter\n")
        self.configure({"opencode": opencode})
        env = dataclasses.replace(self.env, runner=None)
        state = dashboard.refresh(env)
        self.assertIn("opencode", state["stale"])
        self.assertFalse([e for e in state["errors"]
                          if e.startswith("tools:")], state["errors"])
        self.assertTrue([e for e in state["errors"]
                         if e.startswith("opencode:") and opencode in e],
                        state["errors"])

    def test_refresh_under_a_services_minimal_path_finds_the_tools(self):
        sessions = json.dumps({"data": []})
        opencode = self.fake_tool("opencode", """case "$3" in
/api/session) echo '%s' ;;
*) echo '%s' ;;
esac
""" % (sessions, stats([("anthropic", "m", 1.5)])))
        env_for_git = {"PATH": "/usr/bin:/bin", "HOME": self.root,
                       "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@x",
                       "GIT_COMMITTER_NAME": "t",
                       "GIT_COMMITTER_EMAIL": "t@x",
                       "GIT_CONFIG_GLOBAL": "/dev/null",
                       "GIT_CONFIG_SYSTEM": "/dev/null"}
        for args in (["init", "-q", "-b", "main"],
                     ["commit", "-q", "--allow-empty", "-m", "25.1: x"],
                     ["update-ref", "refs/remotes/origin/main", "HEAD"]):
            subprocess.run(["git", *args], cwd=self.main_repo, check=True,
                           env=env_for_git)
        self.configure({"opencode": opencode}, weekly(), credit())
        env = dataclasses.replace(self.env, runner=None)
        with mock.patch.dict(os.environ, {"PATH": "/usr/bin:/bin"}):
            state = dashboard.refresh(env)
        # The fixture has no plan files and no chains, which other sections
        # read; the sections that run a tool are the ones checked.
        ran_tools = ("opencode", "pools", "servers", "lanes", "main",
                     "landed")
        self.assertEqual([e for e in state["errors"]
                          if e.split(":", 1)[0] in ran_tools + ("tools",)],
                         [])
        self.assertEqual([s for s in state["stale"] if s in ran_tools], [])
        self.assertIn("opencode api get", self.pool(
            state, "Anthropic credit")["source"])


class LedgerTest(Fixture):

    def ledger(self, *rows):
        self.ledger_file(ledger_text(*rows))
        return dashboard.refresh(self.env)["ledger"]

    def kinds(self, ledger):
        return [(a["id"], a["kind"]) for a in ledger["anomalies"]]

    def test_a_requested_model_that_differs_from_the_one_that_ran_is_flagged(
            self):
        ledger = self.ledger(dict(
            id="4ca65706", dispatched="2026-10-23T09:20:59Z",
            step="26.46-style", model="claude-sonnet-5-5",
            notes="foreman mode=read-only; cost_usd=2.6459; requested=haiku"))
        self.assertEqual(self.kinds(ledger), [("4ca65706", "model")])
        text = ledger["anomalies"][0]["text"]
        self.assertIn("haiku", text)
        self.assertIn("claude-sonnet-5-5", text)
        self.assertEqual(ledger["anomalies"][0]["step"], "26.46-style")

    def test_a_request_the_model_matches_is_not_flagged(self):
        ledger = self.ledger(
            dict(id="a", model="claude-haiku-5-5",
                 notes="foreman; requested=haiku"),
            dict(id="b", model="claude-haiku-5-5",
                 notes="foreman; requested=anthropic/claude-haiku-5-5#low"),
            dict(id="c", model="yubaba/qwen3.8-27b#medium",
                 notes="foreman; requested=yubaba/qwen3.8-27b#medium"),
            dict(id="d", model="claude-opus-5-5", notes="no request noted"))
        self.assertEqual(ledger["anomalies"], [])
        self.assertEqual(ledger["rows"], 4)

    def test_a_running_row_older_than_a_day_is_flagged(self):
        ledger = self.ledger(
            dict(id="old", dispatched="2026-10-22T11:59:59Z",
                 verdict="running"),
            dict(id="date", dispatched="2026-10-20", verdict="running"),
            dict(id="new", dispatched=iso(HOUR), verdict="running"),
            dict(id="done", dispatched="2026-10-01", verdict="merged"))
        self.assertEqual(self.kinds(ledger),
                         [("old", "stale"), ("date", "stale")])

    def test_one_row_can_have_both_anomalies(self):
        ledger = self.ledger(dict(
            id="x", dispatched="2026-10-01T00:00:00Z", model="opus",
            verdict="running", notes="requested=haiku"))
        self.assertEqual(self.kinds(ledger),
                         [("x", "model"), ("x", "stale")])

    def test_a_missing_ledger_is_an_error_not_an_empty_section(self):
        state = dashboard.refresh(self.env)
        self.assertTrue(any(e.startswith("ledger:") for e in state["errors"]),
                        state["errors"])
        self.assertIn("ledger", state["stale"])

    def test_a_missing_ledger_says_no_ledger_and_where(self):
        state = dashboard.refresh(self.env)
        self.assertIn("ledger: no ledger at %s" % self.env.ledger_path(),
                      state["errors"])

    def test_a_ledger_that_is_not_a_file_says_it_cannot_be_read(self):
        # A directory where the file belongs: open() fails with
        # IsADirectoryError, which is no FileNotFoundError.
        path = self.env.ledger_path()
        os.makedirs(path)
        state = dashboard.refresh(self.env)
        self.assertIn("ledger: cannot read the ledger at %s: Is a directory"
                      % path, state["errors"])
        self.assertIn("ledger", state["stale"])

    def test_a_ledger_without_permission_says_it_cannot_be_read(self):
        # The tests run as root, so a mode of 000 would not refuse the read:
        # the read of this one file raises what a user's would.
        self.ledger_file(ledger_text())
        path = self.env.ledger_path()
        read_text = dashboard.lanes.read_text

        def refuse_the_ledger(name):
            if name == path:
                raise PermissionError(errno.EACCES, "Permission denied", name)
            return read_text(name)

        with mock.patch.object(dashboard.lanes, "read_text",
                               refuse_the_ledger):
            state = dashboard.refresh(self.env)
        self.assertIn("ledger: cannot read the ledger at %s: Permission "
                      "denied" % path, state["errors"])
        self.assertIn("ledger", state["stale"])

    def test_a_header_that_changed_is_refused(self):
        self.ledger_file("id\tstep\n1\t2\n")
        state = dashboard.refresh(self.env)
        self.assertIn("ledger", state["stale"])

    def test_the_recorded_ledger_rows_of_the_haiku_incident(self):
        # Rows 4ca65706 and 824bc413 of 2026-10-23, as foreman wrote them.
        text = read_fixture("dispatch_ledger_excerpt.tsv")
        self.ledger_file(text)
        ledger = dashboard.refresh(self.env)["ledger"]
        self.assertEqual(sorted(a["id"] for a in ledger["anomalies"]
                                if a["kind"] == "model"),
                         ["4ca65706", "824bc413"])


class ChainsTest(Fixture):

    CHAINS = (
        '[providers]\nyubaba = "local"\n'
        '[dcfs-mechanical]\nmodels = ["anthropic/claude-haiku-5-5#low",'
        ' "yubaba/qwen3.8-27b#medium"]\n'
        '[dcfs-reviewer]\nmodels = ["opencode-go/claude-haiku-5-5#high",'
        ' "google/gemini-4-argon#high"]\n'
        '[clerk]\nmodels = ["yubaba/qwen3.8-27b#low"]\n')

    def setUp(self):
        super().setUp()
        self.write(self.chains_path, self.CHAINS)
        self.write(self.pools_path, pool_toml(
            credit(paused_until="2026-11-07T00:00:00Z"),
            dict(name="OpenCode Go", kind="monthly",
                 meter="availability_mark", mark="opencode-go")))

    def chains(self):
        state = dashboard.refresh(self.env)
        return {c["role"]: c for c in state["chains"]}

    def test_a_chain_that_leads_with_a_paused_pool_warns(self):
        mechanical = self.chains()["dcfs-mechanical"]
        self.assertEqual(mechanical["first"],
                         "anthropic/claude-haiku-5-5#low")
        self.assertIn("Anthropic credit", mechanical["warning"])
        self.assertIn("paused", mechanical["warning"])
        self.assertEqual(mechanical["first_available"],
                         "yubaba/qwen3.8-27b#medium")

    def test_a_chain_that_leads_with_a_marked_model_warns(self):
        self.write(self.avail, json.dumps({"marks": {"opencode-go": {
            "reason": "Go usage limit exceeded",
            "until": "2026-10-24T00:00:00Z"}}}))
        reviewer = self.chains()["dcfs-reviewer"]
        self.assertIn("opencode-go", reviewer["warning"])
        self.assertIn("exhausted", reviewer["warning"])
        self.assertEqual(reviewer["first_available"],
                         "google/gemini-4-argon#high")

    def test_a_healthy_chain_has_no_warning(self):
        clerk = self.chains()["clerk"]
        self.assertEqual(clerk["warning"], "")
        self.assertEqual(clerk["first_available"], "yubaba/qwen3.8-27b#low")

    def test_a_chain_with_nothing_available_says_so(self):
        self.write(self.avail, json.dumps({"marks": {
            "yubaba": {"reason": "down", "until": None}}}))
        clerk = self.chains()["clerk"]
        self.assertIsNone(clerk["first_available"])
        self.assertIn("every model", clerk["warning"])

    def test_roles_without_a_chain_are_not_listed(self):
        self.assertNotIn("dcfs-protocol", self.chains())

    def test_a_missing_chain_file_is_an_error(self):
        os.unlink(self.chains_path)
        state = dashboard.refresh(self.env)
        self.assertIn("chains", state["stale"])
        self.assertTrue(any(e.startswith("chains:") for e in state["errors"]),
                        state["errors"])

    def test_a_broken_chain_file_is_an_error(self):
        self.write(self.chains_path, "[nonsense]\nmodels = []\n")
        state = dashboard.refresh(self.env)
        self.assertIn("chains", state["stale"])


class FitTest(Fixture):

    def setUp(self):
        super().setUp()
        self.plan_findings(FINDINGS_HEADER)

    def fit(self):
        return dashboard.refresh(self.env)["fit"]

    def by_model(self, fit):
        return {m["model"]: m for m in fit["models"]}

    def test_reviewer_fields_name_a_model_family_or_none(self):
        names = {
            "dcfs-style-reviewer/claude-haiku-5-5/high": "haiku",
            "dcfs-style-reviewer/sonnet/high": "sonnet",
            "Sonnet (fresh)": "sonnet",
            "Opus": "opus",
            "dcfs-reviewer/claude-opus-5-5/default": "opus",
            "Argon/gemini-4-argon/high": "argon",
            "gemini-3.8-flash-medium": "gemini-flash",
            "Gemini/gemini-3.8-flash-high": "gemini-flash",
            "dcfs-reviewer": "(model not recorded)",
            "orchestrator": "(model not recorded)",
        }
        for field, want in names.items():
            self.assertEqual(dashboard.reviewer_model(field), want, field)

    def test_outcomes_are_open_fixed_rejected_or_decided(self):
        kinds = {
            "": "open", "open": "open", "open, known limit": "open",
            "fixed/merged": "fixed", "fixed in a later round": "fixed",
            "fixed, merged 02035898": "fixed", "merged 1234abcd": "fixed",
            "answered; fixed/merged abc": "fixed",
            "rejected 2026-10-19": "rejected",
            "dropped by orchestrator": "rejected",
            "not done: not found": "rejected",
            "preference note; not changed": "rejected",
            "moot: step cancelled 2026-10-18": "rejected",
            "not fixed": "decided", "to be fixed later": "decided",
            "deferred, not merged": "decided",
            "commit message corrected at merge (1234abcd)": "fixed",
            "decided: option A": "decided", "ruling": "decided",
            "deferred to 25.68b": "decided",
            "russ ruled 2026-10-19: lower-case": "decided",
        }
        for outcome, want in kinds.items():
            self.assertEqual(base.outcome_kind(outcome), want, outcome)

    def test_findings_are_counted_per_reviewer_model(self):
        self.plan_findings(FINDINGS_HEADER + "".join([
            finding("1.1", "Sonnet", "should", "fixed/merged"),
            finding("1.1", "Sonnet", "should", "rejected"),
            finding("1.1", "Sonnet", "nit", ""),
            finding("1.2", "dcfs-style-reviewer/claude-haiku-5-5/high",
                    "blocker", "fixed in a later round"),
            finding("1.2", "Opus", "none", ""),
            finding("1.3", "Opus", "should", "decided"),
        ]))
        fit = self.fit()
        sonnet = self.by_model(fit)["sonnet"]
        self.assertEqual(sonnet["raised"], {"should": 2, "nit": 1})
        self.assertEqual(sonnet["total"], 3)
        self.assertEqual((sonnet["fixed"], sonnet["rejected"],
                          sonnet["open"], sonnet["decided"]), (1, 1, 1, 0))
        haiku = self.by_model(fit)["haiku"]
        self.assertEqual((haiku["raised"], haiku["fixed"]),
                         ({"blocker": 1}, 1))
        opus = self.by_model(fit)["opus"]
        self.assertEqual((opus["total"], opus["decided"]), (1, 1))

    def test_models_are_listed_by_findings_raised(self):
        self.plan_findings(FINDINGS_HEADER + "".join([
            finding("1.1", "Opus", "should", "fixed"),
            finding("1.1", "Sonnet", "should", "fixed"),
            finding("1.1", "Sonnet", "nit", "fixed")]))
        self.assertEqual([m["model"] for m in self.fit()["models"]],
                         ["sonnet", "opus"])

    def test_the_trial_scores_are_read_when_present_and_the_draft_is_marked(
            self):
        self.write(os.path.join(
            self.main_repo, "docs", "plan", "notes", "model-trial-2026-10-21",
            "t1-scores.md"),
            "# T1\n\n## Summary\n\ntext\n\n"
            "| model | recall |\n|---|---|\n| Opus | 6/6 |\n| Haiku | 4/6 |\n\n"
            "## Per model\n\n| x | y |\n|---|---|\n| no | no |\n")
        self.write(self.trial_draft,
                   "# Draft\n\n## Per-model totals\n\n"
                   "| model | all |\n|---|---|\n| haiku-5.5 | 36/5/2 |\n")
        trials = self.fit()["trials"]
        self.assertEqual([t["draft"] for t in trials], [False, True])
        self.assertEqual(trials[0]["header"], ["model", "recall"])
        self.assertEqual(trials[0]["rows"], [["Opus", "6/6"],
                                             ["Haiku", "4/6"]])
        self.assertIn("t1-scores.md", trials[0]["source"])
        self.assertEqual(trials[1]["rows"], [["haiku-5.5", "36/5/2"]])
        self.assertIn("dec-scores-draft.md", trials[1]["source"])

    def test_a_trial_file_under_home_is_shown_with_a_tilde(self):
        env = self.env
        env.environ = {"HOME": self.root}
        self.write(self.trial_draft,
                   "# Draft\n\n## Per-model totals\n\n| a |\n|---|\n| b |\n")
        trials = dashboard.refresh(env)["fit"]["trials"]
        self.assertEqual(trials[0]["source"], "~/dec-scores-draft.md")

    def test_absent_trial_files_are_just_absent(self):
        self.assertEqual(self.fit()["trials"], [])

    def test_a_trial_file_without_its_table_is_noted_not_guessed(self):
        self.write(self.trial_draft, "# Draft\n\nnothing here\n")
        fit = self.fit()
        self.assertEqual(fit["trials"], [])
        self.assertTrue(any("dec-scores-draft.md" in n for n in fit["notes"]),
                        fit["notes"])

    def test_the_sources_are_named(self):
        sources = self.fit()["sources"]
        self.assertIn("docs/plan/review-findings/", sources)


class CostTest(Fixture):

    def tokens(self, run, sessions):
        self.write(os.path.join(self.runs, run, "tokens.json"), json.dumps({
            "sessions": sessions,
            "total": {"cost_usd": sum(s.get("cost_usd") or 0
                                      for s in sessions)}}))

    def cost(self, *rows):
        self.ledger_file(ledger_text(*rows))
        return dashboard.refresh(self.env)["cost"]

    def groups(self, cost):
        return {(g["model"], g["role"]): g for g in cost["groups"]}

    def test_a_merged_steps_cost_and_rounds_are_listed(self):
        self.tokens("25.93", [
            dict(role="single", model="claude-sonnet-5-5", cost_usd=2.5),
            dict(role="review", model="claude-haiku-5-5", cost_usd=0.5)])
        cost = self.cost(
            dict(id="a", step="25.93", agent="claude-cli",
                 model="claude-sonnet-5-5", rounds=2, verdict="merged",
                 notes="foreman mode=single; cost_usd=2.5"))
        self.assertEqual(len(cost["steps"]), 1)
        step = cost["steps"][0]
        self.assertEqual(step["step"], "25.93")
        self.assertEqual(step["rounds"], 2)
        self.assertAlmostEqual(step["cost_usd"], 3.0)

    def test_steps_that_did_not_merge_are_left_out(self):
        self.tokens("25.94", [dict(role="single", model="m", cost_usd=9)])
        cost = self.cost(dict(id="a", step="25.94", rounds=1,
                              verdict="in review"))
        self.assertEqual(cost["steps"], [])
        self.assertEqual(cost["groups"], [])

    def test_runs_of_a_step_with_suffixes_belong_to_the_step(self):
        self.tokens("25.93-review-r2", [
            dict(role="review", model="claude-opus-5-5", cost_usd=1.0)])
        self.tokens("25.93", [
            dict(role="single", model="claude-opus-5-5", cost_usd=2.0)])
        cost = self.cost(dict(id="a", step="25.93", verdict="merged"))
        self.assertAlmostEqual(cost["steps"][0]["cost_usd"], 3.0)

    def test_the_cost_is_grouped_by_model_and_role(self):
        self.tokens("25.1", [
            dict(role="single", model="claude-sonnet-5-5", cost_usd=2.0),
            dict(role="review", model="claude-haiku-5-5", cost_usd=1.0)])
        self.tokens("25.2", [
            dict(role="single", model="claude-sonnet-5-5", cost_usd=4.0)])
        cost = self.cost(
            dict(id="a", step="25.1", rounds=1, verdict="merged"),
            dict(id="b", step="25.2", rounds=3, verdict="merged"))
        groups = self.groups(cost)
        sonnet = groups[("claude-sonnet-5-5", "single")]
        self.assertEqual(sonnet["steps"], 2)
        self.assertAlmostEqual(sonnet["cost_usd"], 6.0)
        self.assertAlmostEqual(sonnet["cost_per_step"], 3.0)
        self.assertAlmostEqual(sonnet["rounds_per_step"], 2.0)
        haiku = groups[("claude-haiku-5-5", "review")]
        self.assertEqual(haiku["steps"], 1)
        self.assertAlmostEqual(haiku["rounds_per_step"], 1.0)

    def test_ledger_rows_without_a_run_add_tokens_and_no_cost(self):
        cost = self.cost(dict(
            id="a", step="12.25", agent="dcfs-implementer",
            model="anthropic/claude-sonnet-5-5#medium", tokens=1000,
            rounds=2, verdict="merged"))
        group = self.groups(cost)[("claude-sonnet-5-5", "dcfs-implementer")]
        self.assertIsNone(group["cost_usd"])
        self.assertEqual(group["tokens"], 1000)
        self.assertEqual(group["steps"], 1)
        self.assertIsNone(cost["steps"][0]["cost_usd"])

    def test_a_foremans_ledger_row_is_not_counted_twice(self):
        self.tokens("25.93", [
            dict(role="single", model="claude-sonnet-5-5", cost_usd=2.5)])
        cost = self.cost(dict(
            id="a", step="25.93", agent="claude-cli",
            model="claude-sonnet-5-5", tokens=5, rounds=1, verdict="merged",
            notes="foreman mode=single; cost_usd=2.5"))
        self.assertEqual([g["role"] for g in cost["groups"]], ["single"])
        self.assertAlmostEqual(cost["steps"][0]["cost_usd"], 2.5)

    def test_unknown_session_costs_are_not_summed_as_zero(self):
        self.tokens("25.93", [dict(role="single", model="m", cost_usd=None)])
        cost = self.cost(dict(id="a", step="25.93", verdict="merged"))
        self.assertIsNone(cost["steps"][0]["cost_usd"])

    def test_the_newest_merged_steps_are_shown(self):
        rows = [dict(id=str(n), step="30.%d" % n, verdict="merged")
                for n in range(20)]
        cost = self.cost(*rows)
        self.assertEqual(len(cost["steps"]), dashboard.COST_STEPS_SHOWN)
        self.assertEqual(cost["steps"][0]["step"], "30.19")

    def test_merged_steps_are_ordered_by_their_place_in_the_ledger(self):
        # 25.1 has two rows and merged on its second (its index within its
        # own rows is 1); 25.2 merged later in the ledger, on its only row.
        cost = self.cost(
            dict(id="a", step="25.1", verdict="useful"),
            dict(id="b", step="25.1", verdict="merged"),
            dict(id="c", step="25.2", verdict="merged"))
        self.assertEqual([st["step"] for st in cost["steps"]],
                         ["25.2", "25.1"])

    def test_a_later_row_of_an_older_step_makes_it_the_newest(self):
        cost = self.cost(
            dict(id="a", step="25.1", verdict="merged"),
            dict(id="b", step="25.2", verdict="merged"),
            dict(id="c", step="25.1", verdict="merged"))
        self.assertEqual([st["step"] for st in cost["steps"]],
                         ["25.1", "25.2"])

    def test_names_that_are_not_steps_are_not_merged_steps(self):
        cost = self.cost(
            dict(id="a", step="-", verdict="merged"),
            dict(id="b", step="clerk", verdict="merged"),
            dict(id="c", step="25.1", verdict="merged"))
        self.assertEqual([st["step"] for st in cost["steps"]], ["25.1"])

    def test_rounds_nobody_recorded_are_unknown_not_zero(self):
        cost = self.cost(
            dict(id="a", step="25.1", model="m", agent="r", rounds="",
                 verdict="merged"),
            dict(id="b", step="25.2", model="m", agent="r", rounds="0",
                 verdict="merged"))
        steps = {st["step"]: st for st in cost["steps"]}
        self.assertIsNone(steps["25.1"]["rounds"])
        self.assertEqual(steps["25.2"]["rounds"], 0)
        group = self.groups(cost)[("m", "r")]
        self.assertEqual(group["rounds_per_step"], 0.0)

    def test_a_group_with_no_recorded_rounds_has_no_average(self):
        cost = self.cost(dict(id="a", step="25.1", model="m", agent="r",
                              verdict="merged"))
        self.assertIsNone(self.groups(cost)[("m", "r")]["rounds_per_step"])

    def test_the_sources_are_named(self):
        cost = self.cost()
        self.assertIn(
            "~/.cache/dcfs-dashboard/dispatch_ledger.tsv",
            cost["sources"])
        self.assertTrue(any("foreman-runs" in s for s in cost["sources"]))


class WeekSpendTest(Fixture):
    """A merged step's spend as a share of the Claude plan's weekly meter."""

    RESETS = "2026-10-30T08:00:00Z"
    # The window before RESETS' week: [2026-10-16T08:00Z, 2026-10-23T08:00Z).
    OLD = "2026-10-18"
    NEW = "2026-10-24T09:00:00Z"
    CLAUDE = dict(agent="dcfs-implementer", model="claude-sonnet-5-5")

    def setUp(self):
        super().setUp()
        self.now = "2026-10-27T12:00:00Z"
        self.write(os.path.join(self.dash, "quota.json"), json.dumps([
            {"pool": "Claude week", "used_pct": 7, "resets": self.RESETS}]),
            age=HOUR)

    def budget(self, *readings):
        """The weekly readings budget.json keeps: (when, percent) pairs."""
        self.write(os.path.join(self.dash, "budget.json"), json.dumps([
            {"when": when, "label": "", "target": None, "actual": pct}
            for when, pct in readings]))

    def cost(self, *rows):
        self.ledger_file(ledger_text(*rows))
        return dashboard.refresh(self.env)["cost"]

    def steps(self, cost):
        return {st["step"]: st for st in cost["steps"]}

    def test_a_steps_share_of_the_weeks_logged_tokens_is_its_percent(self):
        # 2,000,000 logged tokens moved the meter to 40%: 20% per million.
        self.budget(("2026-10-16T08:00:00Z", 0), ("2026-10-19T00:00:00Z", 25),
                    ("2026-10-22T00:00:00Z", 40))
        cost = self.cost(
            dict(id="a", step="25.1", dispatched=self.OLD, tokens=600000,
                 verdict="merged", **self.CLAUDE),
            dict(id="b", step="25.2", dispatched=self.OLD, tokens=300000,
                 agent="dcfs-reviewer", model="claude-opus-5-5",
                 verdict="merged"),
            dict(id="c", step="25.3", dispatched=self.OLD, tokens=1100000,
                 verdict="in review", **self.CLAUDE))
        steps = self.steps(cost)
        self.assertAlmostEqual(steps["25.1"]["week_pct"], 12.0)
        self.assertAlmostEqual(steps["25.2"]["week_pct"], 6.0)
        self.assertNotIn("25.3", steps)

    def test_a_delegated_row_counts_for_its_parent_step(self):
        self.budget(("2026-10-16T08:00:00Z", 0), ("2026-10-22T00:00:00Z", 10))
        cost = self.cost(
            dict(id="a", step="25.1", dispatched=self.OLD, tokens=500000,
                 verdict="merged", **self.CLAUDE),
            dict(id="b", step="survey-7", dispatched=self.OLD, tokens=500000,
                 agent="claude-cli", model="claude-haiku-5-5",
                 notes="foreman mode=read-only; parent=25.1; worker=500000"))
        self.assertAlmostEqual(self.steps(cost)["25.1"]["week_pct"], 10.0)

    def test_rows_that_draw_another_pool_do_not_count(self):
        self.budget(("2026-10-16T08:00:00Z", 0), ("2026-10-22T00:00:00Z", 10))
        cost = self.cost(
            dict(id="a", step="25.1", dispatched=self.OLD, tokens=1000000,
                 verdict="merged", **self.CLAUDE),
            dict(id="b", step="25.1", dispatched=self.OLD, tokens=9000000,
                 agent="agy", model="gemini-3.8-flash",
                 notes="foreman mode=orchestrator; parent=25.1"),
            dict(id="c", step="25.1", dispatched=self.OLD, tokens=9000000,
                 agent="dcfs-style-reviewer",
                 model="anthropic/claude-haiku-5-5#high"),
            dict(id="d", step="25.1", dispatched=self.OLD, tokens=9000000,
                 agent="dcfs-mechanical", model="yubaba/qwen3.8-27b#medium"))
        self.assertAlmostEqual(self.steps(cost)["25.1"]["week_pct"], 10.0)

    def test_each_week_is_converted_by_its_own_readings(self):
        self.budget(("2026-10-16T08:00:00Z", 0), ("2026-10-22T00:00:00Z", 40),
                    ("2026-10-23T08:00:00Z", 0), ("2026-10-26T00:00:00Z", 5))
        cost = self.cost(
            dict(id="a", step="25.1", dispatched=self.OLD, tokens=1000000,
                 **self.CLAUDE),
            dict(id="b", step="25.1", dispatched=self.NEW, tokens=1000000,
                 verdict="merged", **self.CLAUDE))
        step = self.steps(cost)["25.1"]
        self.assertAlmostEqual(step["week_pct"], 45.0)
        windows = cost["week"]["windows"]
        self.assertEqual([w["peak_pct"] for w in windows], [40, 5])
        self.assertEqual([w["resets"] for w in windows],
                         ["2026-10-23T08:00:00Z", self.RESETS])

    def test_the_peak_not_the_last_reading_is_the_weeks_total(self):
        self.budget(("2026-10-16T08:00:00Z", 0), ("2026-10-21T00:00:00Z", 30),
                    ("2026-10-22T00:00:00Z", 20))
        cost = self.cost(dict(id="a", step="25.1", dispatched=self.OLD,
                              tokens=1000000, verdict="merged",
                              **self.CLAUDE))
        self.assertAlmostEqual(self.steps(cost)["25.1"]["week_pct"], 30.0)

    def test_a_week_with_no_reading_is_unknown_not_zero(self):
        self.budget(("2026-10-26T00:00:00Z", 5))
        cost = self.cost(dict(id="a", step="25.1", dispatched=self.OLD,
                              tokens=1000000, verdict="merged",
                              **self.CLAUDE))
        step = self.steps(cost)["25.1"]
        self.assertIsNone(step["week_pct"])
        self.assertEqual(step["week_unconverted"], 1)

    def test_without_a_reset_time_nothing_is_converted_and_it_is_said(self):
        os.remove(os.path.join(self.dash, "quota.json"))
        self.budget(("2026-10-16T08:00:00Z", 0), ("2026-10-22T00:00:00Z", 10))
        cost = self.cost(dict(id="a", step="25.1", dispatched=self.OLD,
                              tokens=1000000, verdict="merged",
                              **self.CLAUDE))
        self.assertIsNone(self.steps(cost)["25.1"]["week_pct"])
        self.assertTrue(any("reset" in n for n in cost["notes"]),
                        cost["notes"])

    def test_rows_without_tokens_are_counted_not_guessed(self):
        self.budget(("2026-10-16T08:00:00Z", 0), ("2026-10-22T00:00:00Z", 10))
        cost = self.cost(
            dict(id="a", step="25.1", dispatched=self.OLD, tokens=1000000,
                 verdict="merged", **self.CLAUDE),
            dict(id="b", step="25.1", dispatched=self.OLD, tokens="",
                 **self.CLAUDE))
        step = self.steps(cost)["25.1"]
        self.assertAlmostEqual(step["week_pct"], 10.0)
        self.assertEqual(step["week_unconverted"], 1)

    def test_a_week_whose_rows_have_no_tokens_is_unconverted_not_divided(self):
        self.budget(("2026-10-16T08:00:00Z", 0), ("2026-10-22T00:00:00Z", 10))
        cost = self.cost(dict(id="a", step="25.1", dispatched=self.OLD,
                              tokens=0, verdict="merged", **self.CLAUDE))
        step = self.steps(cost)["25.1"]
        self.assertIsNone(step["week_pct"])
        self.assertEqual(step["week_unconverted"], 1)
        window = cost["week"]["windows"][0]
        self.assertEqual(window["peak_pct"], 10)
        self.assertIsNone(window["pct_per_mtok"])
        text = "\n".join(dashboard.cost_lines({"cost": cost}))
        self.assertIn("no tokens logged", text)

    def test_a_step_with_no_claude_row_has_no_week_percent(self):
        self.budget(("2026-10-16T08:00:00Z", 0), ("2026-10-22T00:00:00Z", 10))
        cost = self.cost(dict(id="a", step="25.1", dispatched=self.OLD,
                              tokens=900, agent="agy",
                              model="gemini-3.8-flash", verdict="merged"))
        step = self.steps(cost)["25.1"]
        self.assertIsNone(step["week_pct"])
        self.assertEqual(step["week_unconverted"], 0)

    def test_the_mean_is_over_the_merged_steps_with_a_percent(self):
        self.budget(("2026-10-16T08:00:00Z", 0), ("2026-10-22T00:00:00Z", 30))
        cost = self.cost(
            dict(id="a", step="25.1", dispatched=self.OLD, tokens=1000000,
                 verdict="merged", **self.CLAUDE),
            dict(id="b", step="25.2", dispatched=self.OLD, tokens=2000000,
                 verdict="merged", **self.CLAUDE),
            dict(id="c", step="25.3", dispatched=self.OLD, tokens=7000000,
                 verdict="in review", **self.CLAUDE),
            dict(id="d", step="25.4", dispatched=self.OLD, tokens=5,
                 agent="agy", model="gemini-3.8-flash", verdict="merged"))
        # 10,000,000 logged tokens, 30%: 3% per million. 25.1 is 3%, 25.2 6%.
        self.assertAlmostEqual(cost["week"]["per_step"], 4.5)
        self.assertEqual(cost["week"]["steps"], 2)

    def test_the_orchestrators_share_is_said_to_be_left_out(self):
        cost = self.cost()
        self.assertTrue(any("orchestrator" in n for n in cost["notes"]),
                        cost["notes"])

    def test_the_weekly_readings_file_is_a_named_source(self):
        self.assertIn("~/.cache/dcfs-dashboard/budget.json",
                      self.cost()["sources"])

    def test_a_missing_readings_file_is_unknown_not_an_error(self):
        cost = self.cost(dict(id="a", step="25.1", dispatched=self.OLD,
                              tokens=1000, verdict="merged", **self.CLAUDE))
        self.assertIsNone(self.steps(cost)["25.1"]["week_pct"])
        self.assertEqual(self.stderr.getvalue(), "")


def seconds_before_now(when):
    """The age that makes Fixture.write stamp a file at `when`."""
    return NOW.timestamp() - datetime.datetime.fromisoformat(
        when).timestamp()


class ShareTest(Fixture):
    """Each merged step's percent of every pool's weekly quota.

    The fixture has Claude, Gemini and Go rows. In the week to
    2026-10-23T08:00Z the Claude meter peaks at 40% over 2,000,000 tokens
    (20% per million) and Gemini's at 60% used over 2,000,000 tokens (30%
    per million); Go's week peaks at 8% over 500,000 tokens (16% per
    million). The tests work each step's percent out in their comments.
    """

    CLAUDE = dict(agent="dcfs-implementer", model="claude-sonnet-5-5")
    FLASH = dict(agent="agy", model="gemini-3.8-flash")
    GO = dict(agent="dcfs-mechanical", model="opencode-go/glm#high")

    def setUp(self):
        super().setUp()
        self.now = "2026-10-27T12:00:00Z"
        self.write(os.path.join(self.dash, "budget.json"), json.dumps([
            {"when": when, "label": "", "target": None, "actual": pct}
            for when, pct in (("2026-10-16T08:00:00Z", 0),
                              ("2026-10-22T00:00:00Z", 40))]))
        self.write(os.path.join(self.dash, "quota.json"), json.dumps([
            {"pool": "Claude week", "used_pct": 7,
             "resets": "2026-10-30T08:00:00Z"},
            {"pool": "Gemini week", "used_pct": 42,
             "resets": "2026-10-31T03:07:32Z"}]),
            age=seconds_before_now("2026-10-26T10:00:00+00:00"))
        self.write(os.path.join(self.runs, "25.1", "usage.after"),
                   "Gemini Models\tWeekly Limit Remaining\t40%\t"
                   "2026-10-24T03:07:32Z\n",
                   age=seconds_before_now("2026-10-21T12:00:00+00:00"))
        self.write(os.path.join(self.dash, "pools_history.json"), json.dumps([
            {"pool": "OpenCode Go week", "when": "2026-10-21T00:00:00Z",
             "used_pct": 8, "resets": "2026-10-26T00:00:00Z"}]))

    def share(self, *rows):
        self.ledger_file(ledger_text(*rows))
        return dashboard.refresh(self.env)["share"]

    def cells(self, share):
        return {st["step"]: st["pools"] for st in share["steps"]}

    def rows(self):
        return (
            dict(id="a", step="25.1", dispatched="2026-10-18", tokens=1000000,
                 verdict="merged", **self.CLAUDE),
            dict(id="b", step="25.2", dispatched="2026-10-18", tokens=1000000,
                 verdict="merged", **self.CLAUDE),
            dict(id="c", step="survey", dispatched="2026-10-18",
                 tokens=2000000, notes="foreman; parent=25.1", **self.FLASH),
            dict(id="d", step="25.2", dispatched="2026-10-20", tokens=500000,
                 **self.GO))

    def test_a_step_has_a_percent_in_every_pool_it_drew(self):
        share = self.share(*self.rows())
        cells = self.cells(share)
        # 2,000,000 Claude tokens moved the meter to 40%: 20% per million.
        self.assertAlmostEqual(cells["25.1"]["Claude week"]["pct"], 20.0)
        self.assertAlmostEqual(cells["25.2"]["Claude week"]["pct"], 20.0)
        # 2,000,000 Gemini tokens moved it to 60% used: 30% per million,
        # all of it 25.1's through its delegated row.
        self.assertAlmostEqual(cells["25.1"]["Gemini week"]["pct"], 60.0)
        # 500,000 Go tokens moved the week to 8%: 16% per million.
        self.assertAlmostEqual(cells["25.2"]["OpenCode Go week"]["pct"], 8.0)

    def test_a_pool_the_step_did_not_draw_has_no_cell(self):
        cells = self.cells(self.share(*self.rows()))
        self.assertNotIn("Gemini week", cells["25.2"])
        self.assertNotIn("OpenCode Go week", cells["25.1"])

    def test_a_week_without_a_reading_is_unmeasured_not_zero(self):
        os.remove(os.path.join(self.runs, "25.1", "usage.after"))
        cells = self.cells(self.share(*self.rows()))
        self.assertIsNone(cells["25.1"]["Gemini week"]["pct"])
        self.assertEqual(cells["25.1"]["Gemini week"]["unconverted"], 1)

    def test_each_pool_lists_its_weeks_for_the_chart(self):
        share = self.share(*self.rows())
        pools = {p["pool"]: p["weeks"] for p in share["pools"]}
        self.assertEqual(list(pools), [
            "Claude week", "Gemini week",
            "agy Claude/GPT week", "ChatGPT Plus week", "OpenCode Go week"])
        week = pools["Claude week"][0]
        self.assertEqual(week["resets"], "2026-10-23T08:00:00Z")
        self.assertEqual((week["peak_pct"], week["tokens"]), (40, 2000000))
        self.assertAlmostEqual(week["pct_per_mtok"], 20.0)
        self.assertEqual((week["measured"], week["unmeasured"]), (2, 0))
        self.assertAlmostEqual(week["mean_pct"], 20.0)

    def test_the_claude_figures_are_the_cost_panels(self):
        self.ledger_file(ledger_text(*self.rows()))
        state = dashboard.refresh(self.env)
        cost = {st["step"]: st["week_pct"] for st in state["cost"]["steps"]}
        cells = self.cells(state["share"])
        for step, pct in cost.items():
            self.assertAlmostEqual(cells[step]["Claude week"]["pct"], pct)

    def test_a_step_not_merged_is_not_listed(self):
        share = self.share(
            dict(id="a", step="25.1", dispatched="2026-10-18",
                 tokens=1000000, verdict="in review", **self.CLAUDE))
        self.assertEqual(share["steps"], [])

    def test_the_sources_and_the_unmeasurable_are_named(self):
        share = self.share(*self.rows())
        self.assertIn(
            "~/.cache/dcfs-dashboard/dispatch_ledger.tsv",
            share["sources"])
        self.assertIn("~/.cache/dcfs-dashboard/pools_history.json",
                      share["sources"])
        self.assertTrue(any("OpenCode Go" in n and "cost" in n
                            for n in share["notes"]), share["notes"])

    def test_a_bad_history_file_is_named_and_the_rest_still_converts(self):
        self.write(os.path.join(self.dash, "pools_history.json"), "{")
        share = self.share(*self.rows())
        self.assertTrue(any("pools_history.json" in n for n in share["notes"]),
                        share["notes"])
        cells = self.cells(share)
        self.assertAlmostEqual(cells["25.1"]["Claude week"]["pct"], 20.0)
        self.assertIsNone(cells["25.2"]["OpenCode Go week"]["pct"])

    def test_a_bad_budget_file_leaves_the_claude_week_unmeasured(self):
        self.write(os.path.join(self.dash, "budget.json"), "{")
        share = self.share(*self.rows())
        self.assertTrue(any("budget.json" in n for n in share["notes"]),
                        share["notes"])
        self.assertIsNone(self.cells(share)["25.1"]["Claude week"]["pct"])

    def test_a_corrupt_meter_file_leaves_the_other_pools_converting(self):
        self.write(os.path.join(self.dash, "quota.json"), "{")
        share = self.share(*self.rows())
        self.assertTrue(any("meter" in n and "could not be read" in n
                            for n in share["notes"]), share["notes"])
        # quota.json also gave the Claude week its reset time; the Go week
        # has its own history.
        self.assertAlmostEqual(
            self.cells(share)["25.2"]["OpenCode Go week"]["pct"], 8.0)

    def test_a_delegated_row_is_merged_under_the_step_it_names(self):
        share = self.share(
            dict(id="a", step="25.9b", dispatched="2026-10-18",
                 tokens=1000000, verdict="merged",
                 notes="foreman; parent=25.9", **self.CLAUDE))
        cells = self.cells(share)
        self.assertEqual(list(cells), ["25.9"])
        # 1,000,000 tokens moved the meter to 40%.
        self.assertAlmostEqual(cells["25.9"]["Claude week"]["pct"], 40.0)

    def test_a_pool_without_a_reset_time_is_said_not_converted(self):
        os.remove(os.path.join(self.dash, "pools_history.json"))
        share = self.share(*self.rows())
        self.assertTrue(any("reset time for the OpenCode Go week" in n
                            for n in share["notes"]), share["notes"])
        self.assertIsNone(self.cells(share)["25.2"]["OpenCode Go week"]["pct"])

    def test_steps_that_landed_follow_the_merged_ones_in_plan_order(self):
        rows = base.parse_ledger(ledger_text(
            dict(id="a", step="25.1", dispatched="2026-10-18", tokens=1,
                 verdict="merged", **self.CLAUDE),
            dict(id="b", step="25.10", dispatched="2026-10-18", tokens=1,
                 verdict="in review", **self.CLAUDE),
            dict(id="c", step="25.9", dispatched="2026-10-18", tokens=1,
                 verdict="in review", **self.CLAUDE),
            dict(id="d", step="25.9b", dispatched="2026-10-18", tokens=1,
                 verdict="in review", **self.CLAUDE)))
        data = dashboard.share_data(
            self.env, {"errors": []}, rows, [],
            landed=["25.10", "25.9b", "25.9", "99.9", "25.1"])
        self.assertEqual([st["step"] for st in data["steps"]],
                         ["25.1", "25.9", "25.9b", "25.10"])

    def test_the_state_keeps_the_newest_steps_and_weeks(self):
        rows = [dict(id="s%d" % n, step="25.%d" % n, tokens=1,
                     dispatched=(NOW - datetime.timedelta(
                         days=7 * n)).strftime("%Y-%m-%d"),
                     verdict="merged", **self.CLAUDE) for n in range(1, 15)]
        share = self.share(*rows)
        self.assertEqual([st["step"] for st in share["steps"]],
                         ["25.%d" % n for n in range(14, 2, -1)])
        claude = share["pools"][0]
        self.assertEqual(claude["pool"], "Claude week")
        self.assertEqual(len(claude["weeks"]), 8)
        self.assertNotIn("index", claude["weeks"][0])


class PlanCollectTest(Fixture):
    """The cost model's plan: each weekly pool against its target line.

    Now is 2026-10-27T12:00Z. The Claude week reads 7% (at 10-26T10:00Z),
    resets 10-30T08:00Z and so began 10-23T08:00Z; the budget file adds 5%
    on 10-25T00:00Z. Two steps were merged on 10-21, each drawing 20% of the
    previous week (2,000,000 tokens moved that week's meter to 40%), so
    2/7 of a step a day and 20 points a step. The plan's Queue has 5 steps
    left. 2 days 20 hours (2.8333 days) are left in the window.
    """

    CLAUDE = dict(agent="dcfs-implementer", model="claude-sonnet-5-5")
    CHAINS = ('[dcfs-mechanical]\n'
              'models = ["opencode-go/claude-haiku-5-5"]\n')

    def setUp(self):
        super().setUp()
        self.now = "2026-10-27T12:00:00Z"
        self.write(os.path.join(self.dash, "budget.json"), json.dumps([
            {"when": when, "label": "", "target": None, "actual": pct}
            for when, pct in (("2026-10-16T08:00:00Z", 0),
                              ("2026-10-22T00:00:00Z", 40),
                              ("2026-10-25T00:00:00Z", 5))]))
        self.write(os.path.join(self.dash, "quota.json"), json.dumps([
            {"pool": "Claude week", "used_pct": 7,
             "resets": "2026-10-30T08:00:00Z"}]),
            age=seconds_before_now("2026-10-26T10:00:00+00:00"))
        with open(os.path.join(TESTDATA, "pool_price", "README.md"),
                  encoding="utf-8") as f:
            self.plan_file("README.md", f.read())
        self.write(self.chains_path, self.CHAINS)
        self.ledger_file(ledger_text(
            dict(id="a", step="25.1", dispatched="2026-10-21", tokens=1000000,
                 verdict="merged", **self.CLAUDE),
            dict(id="b", step="25.2", dispatched="2026-10-21", tokens=1000000,
                 verdict="merged", **self.CLAUDE)))

    def plan(self):
        return dashboard.refresh(self.env)["plan"]

    def claude(self, plan):
        return next(p for p in plan["pools"] if p["pool"] == "Claude week")

    def test_the_pool_is_placed_against_the_line_to_its_reset(self):
        claude = self.claude(self.plan())
        self.assertEqual(claude["window_start"], "2026-10-23T08:00:00Z")
        self.assertEqual(claude["resets"], "2026-10-30T08:00:00Z")
        self.assertEqual(claude["used_pct"], 7)
        self.assertAlmostEqual(claude["elapsed_pct"], 100 * (4 + 1 / 6) / 7)
        self.assertAlmostEqual(claude["gap_pct"],
                               7 - 100 * (4 + 1 / 6) / 7)

    def test_the_spending_is_the_windows_readings_and_the_current_one(self):
        self.assertEqual(self.claude(self.plan())["spent"], [
            {"when": "2026-10-23T08:00:00Z", "used_pct": 0.0},
            {"when": "2026-10-25T00:00:00Z", "used_pct": 5},
            {"when": "2026-10-26T10:00:00Z", "used_pct": 7}])

    def test_the_forecast_is_the_queues_demand_at_the_measured_cost(self):
        plan = self.plan()
        self.assertEqual(plan["forecast"]["queue_steps"], 5)
        self.assertAlmostEqual(plan["forecast"]["merge_rate"], 2 / 7)
        claude = self.claude(plan)
        days = 2 + 20 / 24
        self.assertAlmostEqual(claude["steps_by_reset"], 2 / 7 * days)
        self.assertAlmostEqual(claude["demand_pct"], 2 / 7 * days * 20)
        self.assertAlmostEqual(claude["forecast_pct"],
                               7 + 2 / 7 * days * 20)
        self.assertAlmostEqual(claude["price"], 2 / 7 * days * 20 / 93)
        self.assertEqual(claude["curve"][-1]["price"], 0.0)

    def test_a_pool_without_review_rows_keeps_no_reserve(self):
        reserve = self.claude(self.plan())["reserve"]
        self.assertAlmostEqual(reserve["remaining_pct"], 93.0)
        self.assertEqual(reserve["review"]["source"], "none")
        self.assertEqual(reserve["reserve_pct"], 0.0)
        self.assertEqual(reserve["state"], "open")
        self.assertEqual(len(self.claude(self.plan())["reserve_curve"]), 13)

    def test_the_reviews_of_the_ledger_set_the_points_per_review(self):
        # Three reviews of 500,000 tokens on top of the two steps' 2,000,000
        # make 3,500,000 tokens in the week that peaked at 40%: 40 / 3.5
        # points per million tokens, so 40 / 7 points a review.
        reviews = [dict(id="r%d" % n, step="25.%d" % n,
                        dispatched="2026-10-21", tokens=500000,
                        task_class="review", agent="dcfs-reviewer",
                        model="claude-sonnet-5-5") for n in range(3, 6)]
        self.ledger_file(ledger_text(
            dict(id="a", step="25.1", dispatched="2026-10-21",
                 tokens=1000000, verdict="merged", **self.CLAUDE),
            dict(id="b", step="25.2", dispatched="2026-10-21",
                 tokens=1000000, verdict="merged", **self.CLAUDE),
            *reviews))
        reserve = self.claude(self.plan())["reserve"]
        self.assertEqual(reserve["review"]["source"], "measured")
        self.assertEqual(reserve["review"]["measured"], 3)
        self.assertAlmostEqual(reserve["review"]["points"], 40 / 7)
        merges = 2 / 7 * (2 + 20 / 24)
        self.assertAlmostEqual(reserve["expected_merges"], merges)
        self.assertAlmostEqual(reserve["reserve_pct"], merges * 40 / 7)

    def test_a_reading_older_than_the_lookback_gives_no_spend_rate(self):
        # The last reading (7%, 10-26T10:00Z) is 26 hours old at 10-27T12:00Z,
        # so it is also the last reading at least six hours old: there is no
        # interval to take a rate over.
        self.assertIsNone(self.claude(self.plan())["spend_forecast"])

    def test_the_free_pools_are_counted_from_the_ledger(self):
        self.ledger_file(ledger_text(
            dict(id="n", step="25.9", dispatched="2026-10-27T11:15:00Z",
                 tokens=500, agent="opencode",
                 model="nvidia/z-ai/glm-5.3-flash")))
        busy = self.plan()["free_pools"]
        nvidia = next(p for p in busy if p["provider"] == "nvidia")
        self.assertEqual(nvidia["hours"][-2]["jobs"], 1)
        self.assertEqual(nvidia["jobs"], 1)
        self.assertEqual([p["provider"] for p in busy],
                         ["nvidia", "cloudflare-workers-ai", "yubaba"])

    def test_the_pick_of_each_role_with_a_chain_is_listed(self):
        picks = self.plan()["picks"]
        self.assertEqual([p["role"] for p in picks], ["dcfs-mechanical"])
        self.assertEqual(picks[0]["model"], "opencode-go/claude-haiku-5-5")
        self.assertEqual(picks[0]["pool"], "OpenCode Go week")

    def test_the_facts_of_each_entry_come_from_the_price_and_the_ledger(self):
        self.write(self.chains_path,
                   '[dcfs-implementer]\n'
                   'models = ["max/claude-sonnet-5-5#medium"]\n')
        plan = self.plan()
        facts = plan["facts"]["dcfs-implementer"][
            "max/claude-sonnet-5-5#medium"]
        self.assertEqual(facts["pool"], "Claude week")
        self.assertAlmostEqual(facts["price"], self.claude(plan)["price"])
        # Each of the two merged steps drew 20 points of the week.
        self.assertAlmostEqual(facts["per_merge"], 20.0)
        self.assertEqual(facts["merged_steps"], 2)

    def test_a_role_with_tiers_is_picked_by_cost_in_the_refresh(self):
        self.write(self.chains_path,
                   '[providers]\nyubaba = "local"\n'
                   '[dcfs-implementer]\n'
                   'models = ["max/claude-sonnet-5-5#medium",'
                   ' "yubaba/qwen3.8-27b#medium"]\n'
                   'tiers = [0, 0]\ntier_penalty = 1.0\n')
        plan = self.plan()
        pick = plan["picks"][0]
        facts = plan["facts"]["dcfs-implementer"]
        # A step costs a share of 20 points of the Claude week, the local
        # server none; but the week's demand leaves a surplus that would
        # expire, so it loses nothing either. The local server's window is
        # zero, so its end is pick_cost.ENDS_NOW, before the week's end.
        claude = facts["max/claude-sonnet-5-5#medium"]
        self.assertEqual((claude["surplus"], claude["window_end"]),
                         (True, "2026-10-30T08:00:00Z"))
        self.assertEqual(pick["model"], "yubaba/qwen3.8-27b#medium")
        self.assertIn("lowest total", pick["why"])
        self.assertEqual(len(pick["candidates"]), 2)

    def test_the_sources_and_the_chain_order_caveat_are_named(self):
        plan = self.plan()
        self.assertIn(
            "~/.cache/dcfs-dashboard/dispatch_ledger.tsv",
            plan["sources"])
        self.assertIn("docs/plan/README.md", plan["sources"])
        self.assertTrue(any("chain order" in n and "by loss" in n
                            for n in plan["notes"]), plan["notes"])

    def test_without_a_chain_file_the_pools_are_still_planned(self):
        os.remove(self.chains_path)
        plan = self.plan()
        self.assertEqual(plan["picks"], [])
        self.assertTrue(any("model_chains.toml" in n for n in plan["notes"]),
                        plan["notes"])
        self.assertIsNotNone(self.claude(plan)["forecast_pct"])

    def test_without_a_queue_the_forecast_is_unknown_and_said(self):
        self.plan_file("README.md", "# Plan\n")
        plan = self.plan()
        self.assertIsNone(self.claude(plan)["forecast_pct"])
        self.assertTrue(any("Queue" in n for n in plan["notes"]),
                        plan["notes"])

    def test_steps_that_landed_in_the_week_count_as_merged(self):
        # A ledger that lags the commits on main still has its steps counted.
        self.ledger_file(ledger_text(
            dict(id="a", step="25.1", dispatched="2026-10-21",
                 tokens=1000000, verdict="in review", **self.CLAUDE),
            dict(id="b", step="25.2", dispatched="2026-10-21",
                 tokens=1000000, verdict="in review", **self.CLAUDE)))
        self.assertEqual(self.plan()["forecast"]["merge_rate"], 0.0)
        self.runner.on(("log", "--first-parent", "main"),
                       "aaaa1111\t2026-10-26T20:00:00Z\t25.1: a thing\n"
                       "bbbb2222\t2026-10-26T19:00:00Z\t25.2: another\n"
                       "cccc3333\t2026-10-26T18:00:00Z\t25.2-r2: a fix\n")
        plan = self.plan()
        self.assertAlmostEqual(plan["forecast"]["merge_rate"], 2 / 7)


def reserve_entry(pool, state, remaining, reserve, resets, days, merges,
                  points, source, measured, why=None):
    """The cost_reserve entry a plan pool carries, as the renderer reads it."""
    figure = {"points": points, "source": source, "measured": measured,
              "why": "%d of 3 reviews measured on %s" % (measured, pool)}
    return {
        "pool": pool, "state": state, "why": why, "resets": resets,
        "days_to_reset": days, "remaining_pct": remaining,
        "reserve_pct": reserve,
        "free_pct": None if remaining is None else max(
            0.0, remaining - reserve),
        "expected_merges": merges, "review": figure, "notes": []}


def plan_pool_row(pool, start, resets, used, **extra):
    """One pool of the plan section; the rest is the pool with no reading."""
    row = {
        "pool": pool, "kind": "weekly", "status": "on track",
        "window_start": start, "resets": resets, "used_pct": used,
        "read_at": iso(600), "elapsed_pct": None, "gap_pct": None,
        "spent": [], "target": [{"when": start, "pct": 0.0},
                                {"when": resets, "pct": 100.0}],
        "forecast_pct": None, "demand_pct": None, "steps_by_reset": None,
        "remaining_pct": None, "days_to_reset": None, "price": None,
        "unit": "pp per pp", "reason": None, "curve": [],
        "reserve": reserve_entry(
            pool, "closed", None, None, resets, None, None, None, "none", 0,
            why="no reading of the pool"),
        "reserve_curve": [], "spend_forecast": None}
    row.update(extra)
    return row


def reserve_curve(resets, values):
    """The reserve at equal steps from NOW to `resets`, as the plan samples
    it."""
    end = base.parse_time(resets)
    return [{"when": base.fmt(NOW + (end - NOW) * k / (len(values) - 1)),
             "reserve_pct": value} for k, value in enumerate(values)]


def plan_curve(resets, prices):
    """Prices at equal steps from NOW to `resets`, as the plan samples them."""
    end = base.parse_time(resets)
    return [{"when": base.fmt(NOW + (end - NOW) * k / (len(prices) - 1)),
             "price": price} for k, price in enumerate(prices)]


def busy_hours(**jobs_at):
    """24 hourly bins from 2026-10-22T13:00Z; `h5=3` is 3 jobs in bin 5."""
    start = datetime.datetime(2026, 10, 22, 13, tzinfo=UTC)
    hours = []
    for k in range(24):
        n = jobs_at.get("h%d" % k, 0)
        hours.append({"start": base.fmt(start + datetime.timedelta(hours=k)),
                      "jobs": n, "tokens": 1000 * n})
    return hours


def busy_pool(provider, **jobs_at):
    hours = busy_hours(**jobs_at)
    return {"provider": provider, "hours": hours,
            "jobs": sum(h["jobs"] for h in hours),
            "idle_hours": sum(1 for h in hours if not h["jobs"])}


def sample_plan():
    """The plan section at NOW (2026-10-23T12:00Z), four pools.

    The Claude week began 10-23T08:00Z and resets 10-30T08:00Z (168 hours, 4
    gone), 40% used, so 60% remains; 3 steps are queued and 0.6 merge a day,
    so 3 merges are expected before the reset, 4 points a review measured on
    4 reviews: a reserve of 12 and 48 free, and the price 0.48 falling by
    0.04 a twelfth of the way to the reset. At 10 points a day it would
    cross the reserve on 10-28T12:00Z with 20% left. The Gemini week has no
    reading. The Argon week is exhausted (closed). The Go week, 50% used and
    resetting in 2.5 days, expects 1.5 merges at the default 7.2 points a
    review: a reserve of 10.8 and 39.2 free; at 11.1 points a day it is
    still 22.2% at the reset.
    """
    return {
        "now": NOW_ISO,
        "sources": ["~/.cache/dcfs-dashboard/dispatch_ledger.tsv",
                    "docs/plan/README.md",
                    "~/.cache/dcfs-dashboard/budget.json"],
        "forecast": {"queue_steps": 3, "merge_rate": 0.6},
        "free_pools": [busy_pool("nvidia", h5=3, h6=1, h23=2),
                       busy_pool("cloudflare-workers-ai"),
                       busy_pool("yubaba", h0=1, h12=4)],
        "pools": [
            plan_pool_row(
                "Claude week", "2026-10-23T08:00:00Z", "2026-10-30T08:00:00Z",
                40, status="under", elapsed_pct=100 * 4 / 168,
                gap_pct=40 - 100 * 4 / 168,
                spent=[{"when": "2026-10-23T08:00:00Z", "used_pct": 0.0},
                       {"when": "2026-10-23T10:00:00Z", "used_pct": 25},
                       {"when": "2026-10-23T12:00:00Z", "used_pct": 40}],
                forecast_pct=70.0, demand_pct=30.0, steps_by_reset=3.0,
                remaining_pct=60.0, days_to_reset=6.8333, price=0.48,
                curve=plan_curve("2026-10-30T08:00:00Z", [
                    round(0.48 - 0.04 * k, 2) for k in range(13)]),
                reserve=reserve_entry(
                    "Claude week", "open", 60.0, 12.0, "2026-10-30T08:00:00Z",
                    6.8333, 3.0, 4.0, "measured", 4),
                reserve_curve=reserve_curve(
                    "2026-10-30T08:00:00Z", [12.0 - k for k in range(13)]),
                spend_forecast={
                    "rate_pct_per_day": 10.0,
                    "points": [{"when": NOW_ISO, "remaining_pct": 60.0},
                               {"when": "2026-10-28T12:00:00Z",
                                "remaining_pct": 20.0}],
                    "crosses": "2026-10-28T12:00:00Z", "across_now": False}),
            plan_pool_row(
                "Gemini week", "2026-10-24T03:07:32Z", "2026-10-31T03:07:32Z",
                None, status="no reading", reason="no reading of the pool"),
            plan_pool_row(
                "Gemini 4 Argon week", "2026-10-21T00:00:00Z",
                "2026-10-28T00:00:00Z", 100, status="exhausted",
                elapsed_pct=100 * 2.5 / 7, gap_pct=100 - 100 * 2.5 / 7,
                spent=[{"when": "2026-10-21T00:00:00Z", "used_pct": 0.0},
                       {"when": "2026-10-23T12:00:00Z", "used_pct": 100}],
                remaining_pct=0, days_to_reset=4.5, price=1.0,
                reason="the pool is exhausted: priced as its replacement",
                curve=plan_curve("2026-10-28T00:00:00Z", [1.0] * 12 + [0.0]),
                reserve=reserve_entry(
                    "Gemini 4 Argon week", "closed", 0.0, 0.0,
                    "2026-10-28T00:00:00Z", 4.5, 2.0, None, "none", 0,
                    why="the pool is used up"),
                reserve_curve=reserve_curve(
                    "2026-10-28T00:00:00Z", [0.0] * 13)),
            plan_pool_row(
                "OpenCode Go week", "2026-10-19T00:00:00Z",
                "2026-10-26T00:00:00Z", 50, elapsed_pct=100 * 4.5 / 7,
                gap_pct=50 - 100 * 4.5 / 7,
                spent=[{"when": "2026-10-19T00:00:00Z", "used_pct": 0.0},
                       {"when": "2026-10-23T12:00:00Z", "used_pct": 50}],
                forecast_pct=130.0, demand_pct=80.0, steps_by_reset=2.5,
                remaining_pct=50.0, days_to_reset=2.5, price=1.0,
                curve=plan_curve("2026-10-26T00:00:00Z", [1.0] * 12 + [0.0]),
                reserve=reserve_entry(
                    "OpenCode Go week", "open", 50.0, 10.8,
                    "2026-10-26T00:00:00Z", 2.5, 1.5, 7.2, "default", 0),
                reserve_curve=reserve_curve(
                    "2026-10-26T00:00:00Z",
                    [round(10.8 - 0.9 * k, 1) for k in range(13)]),
                spend_forecast={
                    "rate_pct_per_day": 11.1,
                    "points": [{"when": NOW_ISO, "remaining_pct": 50.0},
                               {"when": "2026-10-26T00:00:00Z",
                                "remaining_pct": 22.2}],
                    "crosses": None, "across_now": False})],
        "picks": [
            {"role": "dcfs-mechanical", "model": "opencode-go/claude-haiku-5-5",
             "pool": "OpenCode Go week", "unit": "pp per pp", "price": 1.0,
             "cost": 3.0,
             "why": "lowest total 3.00 of 2 measured entries",
             "candidates": [
                 {"entry": "opencode-go/claude-haiku-5-5", "tier": 0,
                  "pool": "OpenCode Go week", "price": 1.0,
                  "price_unit": "pp per pp", "price_why": None,
                  "per_merge": 3.0, "per_merge_unit": "pp",
                  "per_merge_why": None, "cost": 3.0, "penalty": 0,
                  "total": 3.0, "note": None},
                 {"entry": "max/claude-haiku-5-5#low", "tier": 1,
                  "pool": "Claude week", "price": 0.5,
                  "price_unit": "pp per pp", "price_why": None,
                  "per_merge": 4.0, "per_merge_unit": "pp",
                  "per_merge_why": None, "cost": 2.0, "penalty": 2.0,
                  "total": 4.0, "note": None}],
             "skipped": [{"model": "anthropic/claude-haiku-5-5#low",
                          "why": "pool Anthropic credit is paused"}]},
            {"role": "dcfs-reviewer", "model": None, "pool": None,
             "unit": None, "price": None,
             "why": "every model in the chain is blocked",
             "skipped": [{"model": "anthropic/claude-opus-5-5#high",
                          "why": "pool Anthropic credit is paused"}]},
            {"role": "clerk", "model": "yubaba/qwen3.8-27b#medium",
             "pool": "unpooled", "unit": None, "price": None,
             "why": "chain order: the role declares no tiers",
             "candidates": [], "skipped": []}],
        "notes": ["the pick is the choice by loss that model_chain.py pick "
                  "makes"]}


def sample_state():
    return {
        "generated": NOW_ISO,
        "errors": ["lanes: boom"],
        "stale": ["lanes"],
        "pools": [
            {"name": "Claude week", "kind": "weekly", "status": "under",
             "used_pct": 40, "resets": "2026-10-30T08:00:00Z",
             "window_start": "2026-10-23T08:00:00Z", "read_at": iso(600),
             "projected": 80.0, "spare": 15.0, "need_per_day": 8.0,
             "target": 95, "note": "", "source": "foreman 25.93"},
            {"name": "Anthropic credit", "kind": "credit",
             "status": "paused", "used_pct": 96.6, "used_usd": 188.29,
             "ceiling_usd": 195, "unit": "$",
             "resets": "2026-11-07T00:00:00Z",
             "window_start": "2026-10-07T00:00:00Z", "read_at": iso(300),
             "projected": None, "provider": "anthropic",
             "note": "$188.29 recorded at the stop", "source": "stats"},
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
        "followups": {
            "fired": [
                {"id": "F46", "date": "2026-10-23", "owner": "orchestrator",
                 "trigger": "merged:25.110",
                 "what": "show the Go windows on the live dashboard"},
                {"id": "F31", "date": "2026-10-21", "owner": "orchestrator",
                 "trigger": "merged:25.106", "what": "merge 25.106"},
                {"id": "F13", "date": "2026-10-22", "owner": "foreman-2",
                 "trigger": "date:2026-10-23",
                 "what": "give 25.104 an owner"}],
            "open": [
                {"id": "F31", "date": "2026-10-21", "owner": "orchestrator",
                 "trigger": "merged:25.106", "what": "merge 25.106",
                 "state": "fired, not dispatched"},
                {"id": "F46", "date": "2026-10-23", "owner": "orchestrator",
                 "trigger": "merged:25.110",
                 "what": "show the Go windows on the live dashboard",
                 "state": "in flight"},
                {"id": "F6", "date": "2026-10-22", "owner": "feeder",
                 "trigger": "feeder restart",
                 "what": "a monthly canary of fixed known-answer prompts",
                 "state": "waiting"},
                {"id": "F13", "date": "2026-10-22", "owner": "foreman-2",
                 "trigger": "date:2026-10-23", "what": "give 25.104 an owner",
                 "state": "fired"}],
            "closed": 5},
        "titles": {
            "25.94": "25.94 Mission Control (russ)",
            "25.93": "25.93 foreman: kill sessions (russ, 2026-10-22)",
            "25.63": "25.63 the type chain gate (russ)",
            "25.81": "25.81 the reset (orchestrator)",
            "25.59": "25.59 plan.json (russ)",
            "12.25": "12.25 write-through soak (russ)"},
        "main": {"ahead_of_origin": 68},
        "ci": {"read_at": iso(HOUR), "runs": [
            {"run": "1", "workflow": "ci", "commit": "abcd1234",
             "result": "success", "trigger": "push",
             "started": "2026-10-23T10:00:00Z"}]},
        "findings": {"open": 3, "by_severity": {"should": 2, "nit": 1},
                     "by_step": {"25.35": {"should": 2}, "25.36": {"nit": 1}}},
        "working": [
            {"lane": "lane-3", "step": "25.94a",
             "heading": "25.94 Mission Control (russ)", "state": "working",
             "workers": ["foreman claude/sonnet"], "ahead": 2},
            {"lane": "lane-5", "step": "99.9", "heading": "",
             "state": "awaiting merge (orchestrator)", "workers": [],
             "ahead": 1}],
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
        "servers": [
            {"name": "yubaba", "busy": True, "since": iso(2 * HOUR),
             "sessions_in_flight": 2, "stale_open": 0, "read_at": NOW_ISO},
            {"name": "totoro", "busy": False, "since": iso(3 * HOUR),
             "sessions_in_flight": 0, "stale_open": 1, "read_at": NOW_ISO},
            {"name": "nvidia", "busy": False, "since": None,
             "sessions_in_flight": 0, "stale_open": 0, "read_at": NOW_ISO}],
        "ledger": {"rows": 380, "anomalies": [
            {"id": "4ca65706", "step": "26.46-style", "kind": "model",
             "text": "asked for haiku, ran claude-sonnet-5-5"},
            {"id": "ses_old", "step": "12.25", "kind": "stale",
             "text": "running since 2026-10-20"}]},
        "chains": [
            {"role": "dcfs-mechanical",
             "first": "anthropic/claude-haiku-5-5#low",
             "first_available": "yubaba/qwen3.8-27b#medium",
             "warning": "leads with anthropic/claude-haiku-5-5#low, whose "
             "pool Anthropic credit is paused"},
            {"role": "clerk", "first": "yubaba/qwen3.8-27b#low",
             "first_available": "yubaba/qwen3.8-27b#low", "warning": ""}],
        "fit": {
            "sources": ["docs/plan/review-findings/"],
            "notes": [],
            "models": [
                {"model": "sonnet", "raised": {"should": 4, "nit": 6},
                 "total": 10, "fixed": 7, "rejected": 1, "decided": 1,
                 "open": 1},
                {"model": "haiku", "raised": {"blocker": 1, "nit": 2},
                 "total": 3, "fixed": 2, "rejected": 0, "decided": 0,
                 "open": 1}],
            "trials": [
                {"title": "T1 scores", "source":
                 "docs/plan/notes/model-trial-2026-10-21/t1-scores.md",
                 "draft": False, "header": ["model", "recall"],
                 "rows": [["Opus", "6/6"], ["Haiku <5.5>", "4/6"]]},
                {"title": "Decomposed trial", "source":
                 "~/.cache/dcfs-trial/dec-scores-draft.md",
                 "draft": True, "header": ["model", "all"],
                 "rows": [["haiku-5.5", "36/5/2"]]}]},
        "cost": {
            "sources": ["~/.cache/dcfs-dashboard/dispatch_ledger.tsv",
                        "~/.cache/dcfs/foreman-runs/*/tokens.json"],
            "steps": [{"step": "25.93", "rounds": 2, "cost_usd": 3.0,
                       "week_pct": 4.5, "week_unconverted": 0,
                       "models": ["claude-sonnet-5-5/single"]},
                      {"step": "12.25", "rounds": 1, "cost_usd": None,
                       "week_pct": None, "week_unconverted": 2,
                       "models": ["claude-sonnet-5-5/dcfs-implementer"]}],
            "week": {
                "per_step": 4.5, "steps": 1,
                "windows": [{"resets": "2026-10-23T08:00:00Z",
                             "peak_pct": 40, "tokens": 2000000,
                             "pct_per_mtok": 20.0}]},
            "groups": [{"model": "claude-sonnet-5-5", "role": "single",
                        "steps": 1, "cost_usd": 2.5, "cost_per_step": 2.5,
                        "rounds_per_step": 2.0, "tokens": None},
                       {"model": "claude-sonnet-5-5",
                        "role": "dcfs-implementer", "steps": 1,
                        "cost_usd": None, "cost_per_step": None,
                        "rounds_per_step": 1.0, "tokens": 1000}]},
        "share": {
            "sources": ["~/.cache/dcfs-dashboard/dispatch_ledger.tsv",
                        "~/.cache/dcfs-dashboard/budget.json"],
            "pools": [
                {"pool": "Claude week", "weeks": [
                    {"resets": "2026-10-16T08:00:00Z", "peak_pct": 30,
                     "tokens": 1000000, "pct_per_mtok": 30.0, "measured": 1,
                     "unmeasured": 0, "mean_pct": 4.5},
                    {"resets": "2026-10-23T08:00:00Z", "peak_pct": 40,
                     "tokens": 2000000, "pct_per_mtok": 20.0, "measured": 2,
                     "unmeasured": 0, "mean_pct": 9.0}]},
                {"pool": "Gemini week", "weeks": [
                    {"resets": "2026-10-24T03:07:32Z", "peak_pct": None,
                     "tokens": 500000, "pct_per_mtok": None, "measured": 0,
                     "unmeasured": 1, "mean_pct": None}]},
                {"pool": "OpenCode Go week", "weeks": []}],
            "steps": [{"step": "25.93",
                       "pools": {"Claude week": {"pct": 4.5,
                                                 "unconverted": 0},
                                 "Gemini week": {"pct": None,
                                                 "unconverted": 1}}}],
            "notes": ["OpenCode Go: ledger rows carry no cost"]},
        "plan": sample_plan(),
    }


def ended_window(state):
    """The Claude week's reading is of a window that has ended: the
    reserve has a remaining figure and no reserve, as cost_reserve makes
    it."""
    row = state["plan"]["pools"][0]
    row["reserve"].update(
        state="closed", reserve_pct=None, free_pct=None,
        expected_merges=None,
        why="the reading is of a window that has ended; read the pool "
        "again")
    row["reserve_curve"] = []
    row["spend_forecast"] = None
    return row


FOLLOWUPS_HEADER = "id\tdate\towner\ttrigger\twhat\tstatus\n"


def stamp(days_ago):
    """The epoch seconds of the moment `days_ago` days before NOW."""
    return int((NOW - datetime.timedelta(days=days_ago)).timestamp())


def followup(id_, trigger, owner="orchestrator", status="open", what="do it",
             date="2026-10-22"):
    return "\t".join([id_, date, owner, trigger, what, status]) + "\n"


class FollowupsFixture(Fixture):

    # main's subjects, each with its commit's time (%ct %s): 25.71 landed the
    # day before the dashboard's NOW (2026-10-23 12:00 UTC), so a row waiting
    # on it has been fired for a day.
    MERGED_LOG = "%d 25.71: fact-check\n%d plan: x\n" % (stamp(1), stamp(1))
    WAKE = "/h/.config/dcfs/wake-orchestrator.sh"

    def setUp(self):
        super().setUp()
        self.attempted = os.path.join(
            self.root, "cache", "followups-attempted.json")
        self.runner.on(("log", "main", "--format=%ct %s"), self.MERGED_LOG)
        self.runner.on((self.WAKE,), "")
        self.wake_timeouts = []

    def fake_wake(self, argv, timeout):
        self.wake_timeouts.append(timeout)
        done = self.runner(argv)
        return done.returncode, done.stdout + done.stderr

    def followups(self, *rows):
        self.plan_rows(FOLLOWUPS_HEADER + "".join(rows))

    def running_run(self, step, parent=None):
        """A foreman process /proc shows running, out in the runs directory."""
        self.boot_time(NOW - datetime.timedelta(days=1))
        live = os.path.join(self.runs, "live")
        self.write(os.path.join(live, "worker.jsonl"), "{}", age=60)
        argv = ["python3", "-I", "foreman.py", step, self.root, "step-x",
                "/p.md", "--single", "--out", live]
        if parent:
            argv += ["--parent", parent]
        self.make_process(11, argv, started_ticks=0)

    @property
    def wake_env(self):
        return dataclasses.replace(
            self.env, wake_script=self.WAKE, wake_run=self.fake_wake,
            followups_attempted=self.attempted)

    def wakes(self):
        return [c for c in self.runner.calls if c[:1] == [self.WAKE]]


class CollectFollowupsTest(FollowupsFixture):

    def test_a_fired_row_is_collected_and_only_it(self):
        self.followups(
            followup("F1", "merged:25.71", what="triage"),
            followup("F2", "merged:25.72"), followup("F3", "free text"),
            followup("F4", "merged:25.71", status="done: abc"))
        fired = dashboard.refresh(self.env)["followups"]["fired"]
        self.assertEqual(
            [dict(id="F1", date="2026-10-22", owner="orchestrator",
                  trigger="merged:25.71", what="triage")], fired)

    def test_every_open_row_is_listed_with_a_state(self):
        self.followups(
            followup("F1", "merged:25.71", what="triage"),
            followup("F2", "merged:25.72"),
            followup("F3", "free text", owner="foreman-2"))
        self.assertEqual(
            [{"id": "F1", "date": "2026-10-22", "owner": "orchestrator",
              "trigger": "merged:25.71", "what": "triage", "state": "fired"},
             {"id": "F2", "date": "2026-10-22", "owner": "orchestrator",
              "trigger": "merged:25.72", "what": "do it", "state": "waiting"},
             {"id": "F3", "date": "2026-10-22", "owner": "foreman-2",
              "trigger": "free text", "what": "do it", "state": "waiting"}],
            dashboard.refresh(self.env)["followups"]["open"])

    def test_a_running_run_names_a_row_by_step_parent_or_id(self):
        self.followups(
            followup("F1", "merged:25.71", what="triage"),
            followup("F2", "merged:25.72"),
            followup("F3", "free text"))
        self.running_run("25.71", parent="F3")
        states = {r["id"]: r["state"]
                  for r in dashboard.refresh(self.env)["followups"]["open"]}
        self.assertEqual({"F1": "in flight", "F2": "waiting",
                          "F3": "in flight"}, states)

    def test_a_row_fired_over_a_day_without_a_run_is_flagged(self):
        self.followups(
            followup("F1", "merged:25.71", what="old", date="2026-10-20"),
            followup("F2", "date:2026-10-23", what="dated early",
                     date="2026-10-20"),
            followup("F3", "merged:25.71", what="running",
                     date="2026-10-20"))
        self.runner.on(("log", "main", "--format=%ct %s"),
                       "%d 25.71: fact-check\n" % stamp(3))
        self.running_run("25.70", parent="F3")
        states = {r["id"]: r["state"]
                  for r in dashboard.refresh(self.env)["followups"]["open"]}
        self.assertEqual({"F1": "fired, not dispatched", "F2": "fired",
                          "F3": "in flight"}, states)

    def test_the_flag_counts_from_the_firing_not_the_rows_date(self):
        self.followups(
            followup("F1", "merged:25.71", what="old", date="2026-10-20"))
        self.runner.on(("log", "main", "--format=%ct %s"),
                       "%d 25.71: fact-check\n" % stamp(0))
        states = {r["id"]: r["state"]
                  for r in dashboard.refresh(self.env)["followups"]["open"]}
        self.assertEqual({"F1": "fired"}, states)

    def test_the_fire_day_is_the_oldest_commit_naming_the_step(self):
        # Git prints newest first, so the follow-up that landed today comes
        # before the step's first landing three days ago. The fire day
        # stays the first landing's, so the flag is not reset by later work
        # on the same step.
        self.followups(
            followup("F1", "merged:25.71", what="old", date="2026-10-20"))
        self.runner.on(("log", "main", "--format=%ct %s"),
                       "%d 25.71: tools/agents: a fix\n"
                       "%d 25.71: fact-check\n" % (stamp(0), stamp(3)))
        states = {r["id"]: r["state"]
                  for r in dashboard.refresh(self.env)["followups"]["open"]}
        self.assertEqual({"F1": "fired, not dispatched"}, states)

    def test_a_closed_trigger_counts_from_the_rows_date(self):
        # The file records no moment for a closed: trigger (its target was
        # closed some time between the two rows' dates), so the fired row's
        # own date stands in and an old row still flags (russ, 2026-10-24).
        self.followups(
            followup("F1", "closed:F2", what="after F2", date="2026-10-20"),
            followup("F2", "free text", status="done: 25.71"))
        states = {r["id"]: r["state"]
                  for r in dashboard.refresh(self.env)["followups"]["open"]}
        self.assertEqual({"F1": "fired, not dispatched"}, states)

    def test_a_stale_foremen_scan_does_not_flag_fired_rows(self):
        self.followups(
            followup("F1", "date:2026-10-20", what="old", date="2026-10-20"))
        with mock.patch.object(dashboard, "scan_foremen",
                               side_effect=OSError("proc is gone")):
            state = dashboard.refresh(self.env)
        self.assertIn("foremen", state["stale"])
        self.assertEqual(
            {"F1": "fired"},
            {r["id"]: r["state"] for r in state["followups"]["open"]})

    def test_rows_that_are_not_open_are_counted_and_not_listed(self):
        self.followups(
            followup("F1", "free text", status="done: 25.71"),
            followup("F2", "free text", status="closed"),
            followup("F3", "free text", status="standing"),
            followup("F4", "free text", status="superseded: by F5"),
            followup("F5", "free text", status="open: in the queue"))
        section = dashboard.refresh(self.env)["followups"]
        self.assertEqual(4, section["closed"])
        self.assertEqual(["F5"], [r["id"] for r in section["open"]])

    def test_a_row_dated_after_today_is_never_a_negative_age(self):
        self.followups(followup("F1", "date:2026-10-23", date="2026-10-30"))
        section = dashboard.refresh(self.env)["followups"]
        self.assertEqual("fired", section["open"][0]["state"])
        self.assertEqual(0, dashboard.followup_age(
            section["open"][0], datetime.date(2026, 10, 23)))

    def test_git_is_asked_once_and_only_for_a_merged_row(self):
        self.followups(followup("F1", "merged:25.71"),
                       followup("F2", "merged:25.72"))
        dashboard.refresh(self.env)
        logs = [c for c in self.runner.calls if c[-1] == "--format=%ct %s"]
        self.assertEqual(1, len(logs), self.runner.calls)
        self.runner.calls.clear()
        self.followups(followup("F1", "date:2026-01-01"))
        dashboard.refresh(self.env)
        self.assertEqual(
            [], [c for c in self.runner.calls if c[-1] == "--format=%ct %s"])

    def test_a_date_trigger_fires_by_the_clock_of_the_dashboard(self):
        self.followups(followup("F1", "date:2026-10-23"),
                       followup("F2", "date:2026-10-24"))
        fired = dashboard.refresh(self.env)["followups"]["fired"]
        self.assertEqual(["F1"], [f["id"] for f in fired])

    def test_a_missing_file_is_reported_and_the_section_is_stale(self):
        state = dashboard.refresh(self.env)
        self.assertIn("followups", state["stale"])
        self.assertTrue(any(e.startswith("followups:")
                            for e in state["errors"]), state["errors"])

    def test_a_malformed_file_keeps_the_last_good_section(self):
        self.followups(followup("F1", "merged:25.71"))
        first = dashboard.refresh(self.env)
        self.followups(followup("F1", "merged:"))
        second = dashboard.refresh(self.env)
        self.assertEqual(first["followups"], second["followups"])
        self.assertIn("followups", second["stale"])
        self.assertTrue(any(e.startswith("followups:") and "F1.tsv" in e
                            for e in second["errors"]), second["errors"])


class WakeFollowupsTest(FollowupsFixture):

    def test_a_fired_orchestrator_row_wakes_once_and_not_again(self):
        self.followups(followup("F1", "merged:25.71"))
        dashboard.refresh(self.wake_env)
        dashboard.refresh(self.wake_env)
        self.assertEqual(1, len(self.wakes()), self.runner.calls)
        self.assertIn("F1", self.wakes()[0][1])
        with open(self.attempted, encoding="utf-8") as f:
            self.assertEqual(["F1"], json.load(f)["attempted"])

    def test_a_row_that_fires_later_wakes_alone(self):
        self.followups(followup("F1", "merged:25.71"),
                       followup("F2", "merged:25.72"))
        dashboard.refresh(self.wake_env)
        self.runner.on(("log", "main", "--format=%ct %s"),
                       self.MERGED_LOG + "%d 25.72: next\n" % stamp(1))
        dashboard.refresh(self.wake_env)
        self.assertEqual(2, len(self.wakes()))
        self.assertIn("F2", self.wakes()[1][1])
        self.assertNotIn("F1", self.wakes()[1][1])

    def test_nothing_fired_wakes_no_one(self):
        self.followups(followup("F1", "merged:25.72"),
                       followup("F2", "merged:25.71", owner="foreman-2"))
        dashboard.refresh(self.wake_env)
        self.assertEqual([], self.wakes())

    def test_no_wake_script_wakes_no_one(self):
        self.followups(followup("F1", "merged:25.71"))
        dashboard.refresh(self.env)
        self.assertEqual([], self.wakes())

    def test_a_failed_wake_is_one_error_line_and_is_never_repeated(self):
        self.runner.on((self.WAKE,), "", returncode=1, stderr="no switch file")
        self.followups(followup("F1", "merged:25.71"))
        first = dashboard.refresh(self.wake_env)
        second = dashboard.refresh(self.wake_env)
        self.assertEqual(1, len(self.wakes()), self.runner.calls)
        self.assertTrue(any(e.startswith("followups:") and "F1" in e
                            and "no switch file" in e
                            for e in first["errors"]), first["errors"])
        self.assertFalse(any(e.startswith("followups:")
                             for e in second["errors"]), second["errors"])

    def test_a_script_that_hangs_is_cut_off_and_reported_once(self):
        def hanging(argv, timeout):
            raise subprocess.TimeoutExpired(argv, timeout)
        env = dataclasses.replace(self.wake_env, wake_run=hanging)
        self.followups(followup("F1", "merged:25.71"))
        first = dashboard.refresh(env)
        second = dashboard.refresh(env)
        self.assertTrue(any(e.startswith("followups:") and "F1" in e
                            for e in first["errors"]), first["errors"])
        self.assertFalse(any(e.startswith("followups:")
                             for e in second["errors"]), second["errors"])

    def test_the_wait_for_the_script_has_the_documented_bound(self):
        self.followups(followup("F1", "merged:25.71"))
        dashboard.refresh(self.wake_env)
        self.assertEqual([dashboard.WAKE_TIMEOUT], self.wake_timeouts)

    def test_the_real_environment_kills_the_whole_group_on_a_timeout(self):
        env = dashboard.Env.from_environ({"HOME": "/h"})
        self.assertIs(followups.run_in_own_group, env.wake_run)

    def test_a_section_kept_from_an_earlier_refresh_wakes_no_one(self):
        self.followups(followup("F1", "merged:25.71"))
        dashboard.refresh(self.env)
        self.followups(followup("F1", "merged:"))
        dashboard.refresh(self.wake_env)
        self.assertEqual([], self.wakes())

    def test_the_refresh_command_wakes_and_exits_zero(self):
        self.followups(followup("F1", "merged:25.71"))
        out, err = io.StringIO(), io.StringIO()
        self.assertEqual(
            0, dashboard.main(["refresh"], out, err, env=self.wake_env))
        self.assertEqual(1, len(self.wakes()))

    def test_the_real_environment_names_the_wake_script_and_the_state(self):
        env = dashboard.Env.from_environ({"HOME": "/h"})
        self.assertEqual("/h/.config/dcfs/wake-orchestrator.sh",
                         env.wake_script)
        self.assertEqual("/h/.cache/dcfs/followups-attempted.json",
                         env.followups_attempted)


class RenderTest(unittest.TestCase):

    def text(self, state=None):
        return dashboard.render_text(state or sample_state(), UTC)

    def test_both_views_are_present_under_their_names(self):
        text = self.text()
        self.assertIn("OPS", text)
        self.assertIn("PRODUCT", text)
        self.assertLess(text.index("OPS"), text.index("PRODUCT"))

    @staticmethod
    def follow_up_panel(text):
        return text[text.index("Open follow-ups"):
                    text.index("Pools on track")]

    def test_open_follow_ups_come_first_grouped_by_owner(self):
        text = self.text()
        self.assertLess(text.index("Open follow-ups"),
                        text.index("Pools on track"))
        shown = self.follow_up_panel(text)
        # The orchestrator's group first, then the other owners sorted.
        self.assertLess(shown.index("orchestrator"), shown.index("feeder"))
        self.assertLess(shown.index("feeder"), shown.index("foreman-2"))
        # A row fired and not dispatched for over a day sorts first in its
        # group; the file order keeps the rest.
        self.assertLess(shown.index("F31"), shown.index("F46"))
        self.assertLess(shown.index("F46"), shown.index("F13"))
        self.assertRegex(shown, r"F31\s+2d\s+merged:25\.106")
        self.assertIn("merged:25.110", shown)
        self.assertIn("show the Go windows", shown)
        self.assertIn("fired, not dispatched", shown)
        self.assertIn("in flight", shown)
        self.assertIn("waiting", shown)
        self.assertIn("5 closed rows are not listed", shown)

    def test_a_long_follow_up_is_cut_by_followups_shorten(self):
        state = sample_state()
        state["followups"]["open"][0]["what"] = "x" * 200
        shown = self.follow_up_panel(self.text(state))
        cut = "x" * dashboard.FOLLOWUP_WHAT_CHARS
        self.assertIn(cut[:-3] + "...", shown)
        self.assertNotIn(cut, shown)

    def test_no_open_follow_up_says_so(self):
        state = sample_state()
        state["followups"] = {"fired": [], "open": [], "closed": 0}
        shown = self.follow_up_panel(self.text(state))
        self.assertIn("(no open follow-up)", shown)

    def test_a_state_from_before_follow_ups_still_renders(self):
        state = sample_state()
        del state["followups"]
        self.assertIn("(no open follow-up)", self.text(state))

    def test_questions_for_russ_show_newest_first_with_the_answer(self):
        state = sample_state()
        state["questions"] = dashboard.questions_from_followups(
            followups.parse(FOLLOWUPS_HEADER + "".join(QUESTION_ROWS))[0])

        text = self.text(state)

        self.assertIn("Questions for russ", text)
        self.assertLess(text.index("A newer open one?"),
                        text.index("Is the old one answered?"))
        self.assertIn("not yet: F348 first", text)
        self.assertIn("11-07 18:55", text)

    def test_a_state_from_before_questions_still_renders(self):
        state = sample_state()
        state.pop("questions", None)

        self.assertIn("Questions for russ", self.text(state))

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
        self.assertIn("25.94a Mission Control", text)
        self.assertIn("99.9 (no plan entry)", text)
        self.assertIn("Next", text)
        self.assertIn("25.81 the reset", text)
        self.assertIn("Landed in the last 7 days", text)
        self.assertIn("25.93: foreman: kill sessions", text)
        self.assertIn("Milestones", text)
        self.assertIn("12/40", text)
        self.assertIn("diff coverage runs", text)

    def test_next_names_each_step_of_an_entry_and_the_queue(self):
        state = sample_state()
        state["titles"].update({
            "25.72": "25.72 Quota reading (russ)",
            "25.73": "25.73 Lane setup (russ)",
            "25.74": "25.74 Readlink sizing (russ)"})
        state["next"]["entries"] = ["25.72 to 25.74 (merged)",
                                    "25.63 (after 25.64)", "the shell ports"]
        text = self.text(state)
        for line in ("- 25.72 Quota reading", "- 25.73 Lane setup",
                     "- 25.74 Readlink sizing", "- 25.63 the type chain gate",
                     "- the shell ports"):
            self.assertIn(line, text)
        self.assertRegex(text, r"2c1\s+\[queued\] 25\.59 plan\.json")

    def test_a_step_with_no_entry_says_so_in_next(self):
        state = sample_state()
        state["next"]["entries"] = ["25.99"]
        self.assertIn("- 25.99 (no plan entry)", self.text(state))

    def test_landed_lanes_and_foremen_name_their_steps(self):
        text = self.text()
        self.assertRegex(text, r"25\.93 foreman: kill sessions\s+1 commit")
        self.assertRegex(text, r"lane-3\s+working\s+25\.94a Mission Control")
        self.assertRegex(text, r"done\s+step 25\.93 foreman: kill sessions")

    def test_a_lane_awaiting_merge_is_listed_under_lanes_not_waiting(self):
        state = sample_state()
        state["lanes"][1].update(branch="step-99.9", step="99.9", ahead=1,
                                 state="awaiting merge (orchestrator)")
        text = self.text(state)
        waiting = text[text.index("Waiting on russ"):text.index("\nLanes")]
        self.assertNotIn("lane-4", waiting)
        self.assertRegex(text, r"lane-4\s+awaiting merge \(orchestrator\)")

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

    def test_a_lane_that_cannot_count_shows_the_reason(self):
        state = sample_state()
        state["lanes"][1].update(branch="step-1.1", ahead=None,
                                 state="unknown",
                                 ahead_error="not a git repository")
        self.assertRegex(self.text(state),
                         r"lane-4 .*ahead \? \(not a git repository\)")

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

    def test_the_new_ops_panels_are_in_the_text_view(self):
        text = self.text()
        for panel in ("Servers", "Paid credit", "Ledger", "Chains"):
            self.assertIn(panel, text)
        self.assertIn("yubaba", text)
        self.assertRegex(text, r"yubaba\s+busy.*2 in flight")
        self.assertRegex(text, r"totoro\s+idle")
        self.assertIn("$188.29", text)
        self.assertIn("asked for haiku, ran claude-sonnet-5-5", text)
        self.assertIn("Anthropic credit is paused", text)
        self.assertIn("380 rows", text)

    def test_findings_are_shown_by_step_and_severity(self):
        text = self.text()
        self.assertRegex(text, r"25\.35\s+should 2")
        self.assertRegex(text, r"25\.36\s+nit 1")

    def test_the_credit_is_in_its_own_panel_not_among_the_pools(self):
        text = self.text()
        pools = text[text.index("Pools on track"):text.index("Paid credit")]
        self.assertNotIn("Anthropic credit", pools)

    def test_the_fit_panel_names_its_sources_and_marks_the_draft(self):
        text = self.text()
        self.assertIn("Which model is fit for what", text)
        self.assertIn("docs/plan/review-findings/", text)
        self.assertRegex(text, r"sonnet\s+10\b")
        self.assertIn("(draft)", text)
        self.assertIn("dec-scores-draft.md", text)

    def test_the_cost_panel_names_its_sources(self):
        text = self.text()
        self.assertIn("Cost per merged step", text)
        self.assertIn("~/.cache/dcfs-dashboard/dispatch_ledger.tsv", text)
        self.assertRegex(text, r"25\.93 foreman: kill sessions\s+2 rounds\s+"
                         r"\$3\.00")
        self.assertRegex(text, r"12\.25 write-through soak\s+1 round\s+"
                         r"cost unknown")

    def test_the_cost_panel_shows_each_steps_share_of_the_week(self):
        text = self.text()
        self.assertRegex(text, r"25\.93 foreman: kill sessions\s+2 rounds\s+"
                         r"\$3\.00\s+4\.5% of week")
        self.assertRegex(text, r"12\.25 write-through soak\s+1 round\s+"
                         r"cost unknown\s+"
                         r"% of week unknown \(2 rows unconverted\)")
        self.assertRegex(text, r"mean 4\.5% of week per merged step "
                         r"\(1 step\)")
        self.assertRegex(text, r"week to 2026-10-23T08:00:00Z: 40% over "
                         r"2000000 tokens \(20\.0% per million\)")

    def test_the_share_panel_lists_each_pools_weeks(self):
        text = self.text()
        self.assertIn("Quota per merged step", text)
        self.assertRegex(text, r"Claude week\s+week to 2026-10-23T08:00:00Z: "
                         r"mean 9\.0% per step \(2 measured, 0 unmeasured\); "
                         r"40% over 2000000 tokens \(20\.0% per million\)")

    def test_a_week_without_a_reading_is_unmeasured_in_the_text(self):
        text = self.text()
        self.assertRegex(text, r"Gemini week\s+week to 2026-10-24T03:07:32Z: "
                         r"unmeasured \(no meter reading over 500000 tokens; "
                         r"0 measured, 1 unmeasured\)")
        self.assertRegex(text, r"OpenCode Go week\s+no ledger rows")

    def test_the_share_panel_gives_each_steps_percent_per_pool(self):
        text = self.text()
        self.assertRegex(text, r"25\.93 foreman: kill sessions\s+"
                         r"Claude week 4\.5%, Gemini week unmeasured")
        self.assertIn("ledger rows carry no cost", text)

    def test_a_week_with_a_peak_and_no_merged_step_says_so(self):
        state = sample_state()
        week = state["share"]["pools"][0]["weeks"][1]
        week.update(measured=0, mean_pct=None)
        self.assertRegex(self.text(state), r"week to 2026-10-23T08:00:00Z: "
                         r"no merged step measured \(0 measured, 0 unmeasured"
                         r"\); 40% over 2000000 tokens")

    def test_a_week_with_a_peak_and_no_tokens_says_so(self):
        state = sample_state()
        state["share"]["pools"][0]["weeks"][1].update(
            tokens=0, pct_per_mtok=None, mean_pct=None)
        self.assertRegex(self.text(state), r"week to 2026-10-23T08:00:00Z: "
                         r"40% and no tokens logged")

    def test_a_step_that_drew_no_pool_says_so(self):
        state = sample_state()
        state["share"]["steps"][0]["pools"] = {}
        self.assertRegex(self.text(state), r"25\.93 foreman: kill sessions\s+"
                         r"no pool drawn")

    def test_small_figures_keep_their_digits(self):
        state = sample_state()
        state["share"]["pools"][0]["weeks"][1].update(
            mean_pct=0.0123, pct_per_mtok=0.01)
        state["share"]["steps"][0]["pools"]["Claude week"]["pct"] = 0.0456
        text = self.text(state)
        self.assertIn("mean 0.012% per step", text)
        self.assertIn("(0.01% per million)", text)
        self.assertRegex(text, r"Claude week 0\.046%,")

    def test_the_plan_gives_each_pool_its_reserve_and_what_is_free(self):
        text = self.text()
        self.assertIn("Cost model: reserve and free to spend", text)
        self.assertNotIn("against the line", text)
        self.assertIn("docs/plan/README.md", text)
        self.assertRegex(
            text, r"Claude week\s+open\s+remaining 60%, reserve 12% for "
            r"deciding reviews until the reset \(3\.0 expected merges x 4 "
            r"points per review, measured on 4 reviews\), free 48%")
        self.assertRegex(
            text, r"OpenCode Go week\s+open\s+remaining 50%, reserve 10\.8% "
            r"for deciding reviews until the reset \(1\.5 expected merges x "
            r"7\.2 points per review, the default: only 0 measured\), "
            r"free 39\.2%")

    def test_the_plan_gives_the_time_to_reset_and_the_price(self):
        text = self.text()
        self.assertRegex(text, r"resets in 6\.8 days, price 0\.48")
        self.assertIn("price 0.48 -> 0.36 -> 0.24 -> 0.12 -> 0.00", text)

    def test_the_plan_says_where_the_spending_would_cross_the_reserve(self):
        self.assertRegex(
            self.text(), r"at 10 points a day it would cross the reserve on "
            r"2026-10-28T12:00:00Z")

    def test_a_pool_that_would_not_reach_the_reserve_says_what_lapses(self):
        self.assertRegex(
            self.text(), r"at 11\.1 points a day it would still hold 22\.2% "
            r"at the reset, which lapses unspent")

    def test_a_pool_already_across_the_reserve_says_so(self):
        state = sample_state()
        row = state["plan"]["pools"][3]
        row["reserve"].update(state="reviews only", free_pct=0.0,
                              why="nothing is free")
        row["spend_forecast"].update(crosses=NOW_ISO, across_now=True)
        text = self.text(state)
        self.assertRegex(text, r"OpenCode Go week\s+reviews only\s+remaining")
        self.assertRegex(text, r"free 0%; nothing is free")
        self.assertIn("already across the reserve: only deciding reviews "
                      "may spend", text)

    def test_a_pool_whose_window_has_ended_says_so_in_the_text(self):
        state = sample_state()
        ended_window(state)
        self.assertRegex(self.text(state), r"Claude week\s+closed\s+the "
                         r"reading is of a window that has ended")

    def test_only_the_weekly_pools_keep_a_reserve(self):
        state = sample_state()
        monthly = dict(state["plan"]["pools"][0], pool="OpenCode Go",
                       kind="monthly")
        state["plan"]["pools"].append(monthly)
        self.assertNotRegex(self.text(state), r"(?m)^  OpenCode Go {2,}")

    def test_a_pool_with_no_spend_rate_says_so(self):
        state = sample_state()
        state["plan"]["pools"][0]["spend_forecast"] = None
        self.assertIn("no spend rate yet", self.text(state))

    def test_a_pool_that_cannot_be_planned_says_why(self):
        text = self.text()
        self.assertRegex(text, r"Gemini week\s+closed\s+no reading of the "
                         r"pool")
        self.assertRegex(text, r"Gemini 4 Argon week\s+closed\s+remaining 0%,"
                         r" reserve 0% for deciding reviews until the reset "
                         r"\(no reserve is kept: 0 of 3 reviews measured on "
                         r"Gemini 4 Argon week\), free 0%; the pool is used "
                         r"up")

    def test_the_free_pools_show_how_busy_each_was_each_hour(self):
        text = self.text()
        self.assertIn("jobs started per hour over the last day", text)
        self.assertRegex(text, r"nvidia\s+6 jobs, 21 of 24 hours idle\s+"
                         r"\.{5}31\.{16}2\b")
        self.assertRegex(text, r"(?m)cloudflare-workers-ai\s+0 jobs, 24 of 24 "
                         r"hours idle\s+\.{24}$")
        self.assertRegex(text, r"yubaba\s+5 jobs, 22 of 24 hours idle\s+"
                         r"1\.{11}4\.{11}")

    def test_an_hour_of_ten_or_more_jobs_is_a_plus(self):
        state = sample_state()
        state["plan"]["free_pools"] = [busy_pool("nvidia", h0=12)]
        self.assertRegex(self.text(state), r"nvidia\s+12 jobs.*\s\+\.{23}")

    def test_the_picks_name_the_pool_each_role_draws_and_why(self):
        text = self.text()
        self.assertIn("Cost model: which pool each role draws", text)
        self.assertRegex(text, r"dcfs-mechanical\s+opencode-go/claude-haiku-"
                         r"5-5\s+OpenCode Go week\s+price 1\.00")
        self.assertIn("skipped anthropic/claude-haiku-5-5#low (pool "
                      "Anthropic credit is paused)", text)
        self.assertRegex(text, r"clerk\s+yubaba/qwen3\.8-27b#medium\s+"
                         r"unpooled\s+no price")
        self.assertRegex(text, r"(?s)dcfs-reviewer\s+no model.*every model in "
                         r"the chain is blocked")

    def test_the_picks_show_the_candidates_figures_and_the_winners_why(self):
        text = self.text()
        self.assertIn("lowest total 3.00 of 2 measured entries", text)
        self.assertIn(
            "opencode-go/claude-haiku-5-5: tier 0, OpenCode Go week, price "
            "1.00, per merge 3.00 pp, cost 3.00, penalty 0.00, total 3.00",
            text)
        self.assertIn(
            "max/claude-haiku-5-5#low: tier 1, Claude week, price 0.50, per "
            "merge 4.00 pp, cost 2.00, penalty 2.00, total 4.00", text)

    def test_the_picks_no_longer_say_the_choice_is_for_a_later_slice(self):
        text = self.text()
        self.assertNotIn("today's chain order", text)
        self.assertNotIn("later slice", text)

    def test_a_pick_from_an_older_state_without_candidates_still_shows(self):
        state = sample_state()
        for pick in state["plan"]["picks"]:
            pick.pop("candidates", None)
        self.assertIn("dcfs-mechanical", self.text(state))

    def test_a_paid_pools_price_is_in_points_per_dollar(self):
        state = sample_state()
        state["plan"]["picks"][0].update(price=2.14, unit="pp per usd")
        self.assertIn("price 2.14 per $", self.text(state))

    def test_the_plan_is_marked_stale_when_its_collector_failed(self):
        state = sample_state()
        state["stale"].append("plan")
        self.assertRegex(self.text(state), r"Cost model: reserve and free to "
                         r"spend\s+\[stale")

    def test_a_state_without_a_plan_still_renders(self):
        state = sample_state()
        del state["plan"]
        self.assertIn("Cost model", self.text(state))

    def test_unknown_rounds_are_not_shown_as_zero(self):
        state = sample_state()
        state["cost"]["steps"][1]["rounds"] = None
        state["cost"]["groups"][1]["rounds_per_step"] = None
        text = self.text(state)
        self.assertRegex(text, r"12\.25 write-through soak\s+rounds unknown\s+"
                         r"cost unknown")
        self.assertNotIn("None", text)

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


class RenderHtmlTest(unittest.TestCase):

    def html(self, state=None):
        return dashboard.render_html(state or sample_state(), UTC)

    def test_the_page_matches_the_golden_file(self):
        self.assertEqual(self.html(), read_fixture("dashboard_golden.html"))

    def test_open_follow_ups_are_the_first_panel_of_ops(self):
        page = self.html()
        first = page.index("<h2>Open follow-ups")
        self.assertLess(page.index('id="ops"'), first)
        self.assertLess(first, page.index("<h2>Pools on track"))
        panel = page[first:page.index("<h2>Pools on track")]
        for text in ("F46", "F31", "F13", "foreman-2", "orchestrator",
                     "fired, not dispatched", "5 closed rows are not listed"):
            self.assertIn(text, panel)

    def test_a_row_not_dispatched_is_flagged(self):
        page = self.html()
        self.assertIn('class="chip status-fired-not-dispatched"', page)

    def test_no_open_follow_up_says_so_on_the_page(self):
        state = sample_state()
        state["followups"] = {"fired": [], "open": [], "closed": 0}
        self.assertIn("(no open follow-up)", self.html(state))

    def test_the_page_is_one_self_contained_file(self):
        page = self.html()
        self.assertTrue(page.startswith("<!DOCTYPE html>"))
        for forbidden in ("http://", "https://", "<link", "<img", "@import",
                          "url(", "src=", "fetch(", "XMLHttpRequest"):
            self.assertNotIn(forbidden, page)
        self.assertEqual(page.count("<style>"), 1)

    def test_nothing_on_the_page_refreshes_itself(self):
        page = self.html()
        self.assertNotIn("http-equiv", page)
        for timer in ("setInterval", "setTimeout", "requestAnimationFrame"):
            self.assertNotIn(timer, page)

    def test_the_only_script_computes_reading_ages_on_load(self):
        page = self.html()
        self.assertEqual(page.count("<script>"), 1)
        script = page[page.index("<script>"):page.index("</script>")]
        self.assertIn("data-read", script)
        self.assertIn("Date", script)

    def test_every_pool_has_a_status_class_and_a_label(self):
        state = sample_state()
        statuses = ["on track", "under", "over", "cannot finish",
                    "exhausted", "paused"]
        state["pools"] = [
            {"name": "pool %d" % n, "kind": "weekly", "status": status,
             "used_pct": 50, "resets": "2026-10-30T08:00:00Z",
             "window_start": "2026-10-23T08:00:00Z", "read_at": iso(60),
             "note": "", "source": "x"}
            for n, status in enumerate(statuses)]
        page = self.html(state)
        for status in statuses:
            css = status.replace(" ", "-")
            self.assertIn('class="chip status-%s"' % css, page)
            self.assertIn(">%s<" % status, page)

    def test_a_bar_shows_used_against_time_elapsed(self):
        page = self.html()
        # Claude week: 40% used, 4 of the window's 168 hours gone.
        self.assertIn('class="used" style="width:40%"', page)
        self.assertIn('class="elapsed" style="left:2.4%"', page)

    def test_bars_clamp_to_the_track(self):
        state = sample_state()
        state["pools"][0]["used_pct"] = 140
        state["pools"][0]["window_start"] = "2026-10-25T00:00:00Z"
        page = self.html(state)
        self.assertNotIn("width:140", page)
        self.assertIn('class="used" style="width:100%"', page)
        self.assertIn('class="elapsed" style="left:0.0%"', page)

    def test_a_pool_with_no_window_has_no_elapsed_mark(self):
        state = sample_state()
        state["pools"] = [state["pools"][2]]
        self.assertNotIn('class="elapsed"', self.html(state))

    def test_text_from_the_state_is_escaped(self):
        state = sample_state()
        state["waiting"][0]["text"] = "<script>alert(1)</script> & more"
        page = self.html(state)
        self.assertNotIn("<script>alert(1)", page)
        self.assertIn("&lt;script&gt;alert(1)&lt;/script&gt; &amp; more", page)

    def test_reading_ages_have_a_server_rendered_fallback(self):
        page = self.html()
        self.assertIn('data-read="%s">read 10 min ago' % iso(600), page)

    def test_every_panel_is_on_the_page(self):
        page = self.html()
        for panel in ("Open follow-ups", "Pools on track", "Quota burn rate",
                      "Waiting on russ", "Merged and CI", "Liveness",
                      "Questions for russ"):
            self.assertIn(panel, page)

    def test_the_questions_panel_lists_the_answer_and_when(self):
        state = sample_state()
        state["questions"] = dashboard.questions_from_followups(
            followups.parse(FOLLOWUPS_HEADER + "".join(QUESTION_ROWS))[0])

        page = self.html(state)

        self.assertIn("not yet: F348 first", page)
        self.assertIn("11-07 18:55", page)
        self.assertLess(page.index("A newer open one?"),
                        page.index("Is the old one answered?"))

    def test_the_deleted_panels_are_not_on_the_page(self):
        page = self.html()
        for title in ("Foremen", "Lanes", "Servers", "Paid credit",
                      "OpenRouter", "Findings", "Ledger anomalies", "Chains",
                      "Which model is fit for what", "Cost per merged step",
                      "Quota per merged step", dashboard.PLAN_TITLE,
                      "Cost model: which pool each role draws",
                      "Being worked on", "Next",
                      "Landed in the last 7 days", "Milestones"):
            self.assertNotIn("<h2>%s" % title, page)

    def test_the_quota_burn_rate_panel_has_charts(self):
        page = self.html()
        self.assertIn("<h2>Quota burn rate", page)
        self.assertIn('<svg class="chart', page)

    def svg(self, pool, kind, state=None):
        found = [svg for svg in re.findall(
            r'<svg class="chart %s".*?</svg>' % kind,
            self.html(state), re.DOTALL) if 'data-pool="%s"' % pool in svg]
        self.assertEqual(len(found), 1, (pool, kind))
        return found[0]

    def points(self, svg, css_class):
        found = re.search(r'<polyline class="%s" points="([^"]*)"' % css_class,
                          svg)
        self.assertIsNotNone(found, css_class)
        return found.group(1)

    @staticmethod
    def spot(when, start, end, value, top):
        """Where the chart puts a time and a value, as the points attribute
        writes it."""
        t0, t1 = (base.parse_time(t) for t in (start, end))
        x = dashboard.CHART_LEFT + (base.parse_time(when) - t0) / (
            t1 - t0) * (dashboard.CHART_RIGHT - dashboard.CHART_LEFT)
        y = dashboard.CHART_BOTTOM - value / top * (
            dashboard.CHART_BOTTOM - dashboard.CHART_TOP)
        return "%.1f,%.1f" % (x, y)

    def test_each_pool_with_a_reading_has_a_reserve_chart_and_a_price_chart(
            self):
        page = self.html()
        self.assertEqual(page.count('<svg class="chart reserve"'), 3)
        self.assertEqual(page.count('<svg class="chart price"'), 3)
        # No reading: no chart.
        self.assertNotIn('data-pool="Gemini week"', page)

    def test_there_is_no_target_line(self):
        svg = self.svg("Claude week", "reserve")
        self.assertNotIn('class="target"', svg)
        self.assertNotIn('class="spent"', svg)

    def test_the_remaining_points_are_drawn_through_the_readings(self):
        svg = self.svg("Claude week", "reserve")
        start, resets = "2026-10-23T08:00:00Z", "2026-10-30T08:00:00Z"
        want = " ".join(self.spot(when, start, resets, left, 100) for when, left
                        in (("2026-10-23T08:00:00Z", 100),
                            ("2026-10-23T10:00:00Z", 75),
                            ("2026-10-23T12:00:00Z", 60)))
        self.assertEqual(self.points(svg, "remaining"), want)
        self.assertEqual(want, "40.0,12.0 43.1,40.0 46.2,56.8")

    def test_the_reserve_is_drawn_from_now_and_falls_to_zero_at_the_reset(
            self):
        svg = self.svg("Claude week", "reserve")
        points = self.points(svg, "reserve").split()
        self.assertEqual(len(points), 13)
        self.assertEqual(points[0], "46.2,110.6")
        self.assertEqual(points[-1], "300.0,124.0")

    def test_the_forecast_runs_from_now_to_where_it_crosses_the_reserve(self):
        svg = self.svg("Claude week", "reserve")
        self.assertIn('<line class="forecast" x1="46.2" y1="56.8" '
                      'x2="231.9" y2="101.6"', svg)
        self.assertIn('<circle class="cross" cx="231.9" cy="101.6" r="4"', svg)
        self.assertIn('<circle class="now" cx="46.2" cy="56.8"', svg)

    def test_a_forecast_that_never_crosses_runs_to_the_reset(self):
        svg = self.svg("OpenCode Go week", "reserve")
        # 22.2% are left at the reset: lost unspent.
        self.assertIn('<line class="forecast" x1="', svg)
        self.assertIn('x2="300.0" y2="99.1"', svg)
        self.assertIn('<circle class="forecast-end" cx="300.0" cy="99.1"', svg)
        self.assertNotIn('class="cross"', svg)

    def test_a_pool_with_one_reading_is_a_point_not_a_line(self):
        state = sample_state()
        state["plan"]["pools"][0]["spent"] = [
            {"when": "2026-10-23T12:00:00Z", "used_pct": 40}]
        svg = self.svg("Claude week", "reserve", state)
        self.assertNotIn('<polyline class="remaining"', svg)
        self.assertIn('<circle class="now" cx="46.2" cy="56.8"', svg)

    def test_a_pool_whose_window_has_ended_has_no_reserve_chart(self):
        state = sample_state()
        ended_window(state)
        page = self.html(state)
        self.assertNotIn('class="chart reserve" data-pool="Claude week"',
                         page)
        self.assertEqual(page.count('<svg class="chart reserve"'), 2)

    def test_a_pool_with_no_window_draws_no_reserve_chart(self):
        state = sample_state()
        state["plan"]["pools"][0]["window_start"] = None
        self.assertEqual(self.html(state).count(
            '<svg class="chart reserve"'), 2)

    def test_a_pool_that_cannot_be_forecast_draws_no_forecast(self):
        svg = self.svg("Gemini 4 Argon week", "reserve")
        self.assertNotIn('class="forecast', svg)
        self.assertNotIn('class="cross"', svg)
        self.assertIn('<circle class="now"', svg)

    def test_the_axis_stays_at_100_whatever_the_forecast(self):
        svg = self.svg("OpenCode Go week", "reserve")
        self.assertIn(">100%<", svg)
        self.assertNotIn(">130%<", svg)

    def test_the_price_curve_falls_to_zero_at_the_reset(self):
        svg = self.svg("Claude week", "price")
        points = self.points(svg, "price-curve").split()
        self.assertEqual(len(points), 13)
        self.assertEqual(points[0], "40.0,70.2")
        self.assertEqual(points[1], "61.7,74.7")
        self.assertEqual(points[-1], "300.0,124.0")
        self.assertIn('<circle class="now" cx="40.0" cy="70.2"', svg)

    def test_an_exhausted_pools_price_stays_full_then_drops_at_the_reset(self):
        points = self.points(self.svg("Gemini 4 Argon week", "price"),
                             "price-curve").split()
        self.assertEqual(points[0], "40.0,12.0")
        self.assertEqual(points[-2], "278.3,12.0")
        self.assertEqual(points[-1], "300.0,124.0")

    def test_a_chart_is_labelled_for_a_reader_who_cannot_see_it(self):
        reserve = self.svg("Claude week", "reserve")
        self.assertIn(
            'role="img" aria-label="Claude week: 60% remaining, 12% reserved '
            'for deciding reviews, 48% free, would cross the reserve on '
            '2026-10-28T12:00:00Z"', reserve)
        self.assertIn("<title>Claude week: 60% remaining", reserve)
        go = self.svg("OpenCode Go week", "reserve")
        self.assertIn("39.2% free, would still hold 22.2% at the reset", go)
        argon = self.svg("Gemini 4 Argon week", "reserve")
        self.assertIn("0% free, no spend forecast", argon)
        price = self.svg("Claude week", "price")
        self.assertIn('aria-label="Claude week price: 0.48 now, falling to 0 '
                      'at the reset"', price)

    def test_a_pool_already_across_the_reserve_is_labelled_so(self):
        state = sample_state()
        state["plan"]["pools"][3]["spend_forecast"].update(
            crosses=NOW_ISO, across_now=True)
        svg = self.svg("OpenCode Go week", "reserve", state)
        self.assertIn("39.2% free, already across the reserve", svg)

    def test_a_series_is_never_told_apart_by_colour_alone(self):
        svg = self.svg("Claude week", "reserve")
        for word in (">remaining<", ">reserve<", ">forecast<"):
            self.assertIn(word, svg)
        self.assertIn("stroke-dasharray", dashboard.PAGE_CSS)

    def test_the_charts_use_the_pages_ink_not_new_colours(self):
        rules = re.findall(r"svg\.chart[^{]*\{[^}]*\}", dashboard.PAGE_CSS)
        self.assertTrue(rules)
        for rule in rules:
            self.assertNotIn("#", rule)

    def test_the_gate_state_is_a_chip_open_reviews_only_or_closed(self):
        state = sample_state()
        state["plan"]["pools"][3]["reserve"].update(
            state="reviews only", why="nothing is free")
        page = self.html(state)
        for css, word in (("open", "open"), ("closed", "closed"),
                          ("reviews-only", "reviews only")):
            self.assertIn('<span class="chip status-%s">%s</span>'
                          % (css, word), page)
            self.assertIn(".status-%s" % css, dashboard.PAGE_CSS)

    def test_the_free_pools_have_a_chart_of_jobs_per_hour(self):
        page = self.html()
        self.assertEqual(page.count('<svg class="chart busy"'), 3)
        self.assertIn("Free pools: jobs started per hour over the last day",
                      page)
        self.assertIn("idle hours here are lost for good", page)

    def test_a_busy_chart_has_a_bar_for_each_hour_with_jobs(self):
        svg = self.svg("nvidia", "busy")
        self.assertEqual(svg.count('class="busy-bar"'), 3)
        self.assertEqual(svg.count('class="idle-bar"'), 21)
        # Hour 5 has the most jobs (3) and so the full height; hour 6, a
        # third of it.
        self.assertIn('<rect class="busy-bar" x="95.2" y="12.0" width="8.8" '
                      'height="112.0"', svg)
        self.assertIn('<rect class="busy-bar" x="106.0" y="86.7" width="8.8" '
                      'height="37.3"', svg)

    def test_an_idle_pool_has_only_idle_bars(self):
        svg = self.svg("cloudflare-workers-ai", "busy")
        self.assertEqual(svg.count('class="busy-bar"'), 0)
        self.assertEqual(svg.count('class="idle-bar"'), 24)

    def test_a_busy_chart_is_labelled_and_has_a_table(self):
        svg = self.svg("nvidia", "busy")
        self.assertIn('aria-label="nvidia: 6 jobs in the last 24 hours, 21 of '
                      '24 hours idle"', svg)
        self.assertIn(">24 hours ago<", svg)
        self.assertIn(">now<", svg)
        page = self.html()
        self.assertRegex(page, r"nvidia</td><td class=\"num\">6</td>"
                         r"<td class=\"num\">21</td>")

    def test_a_state_without_a_plan_still_renders_the_page(self):
        state = sample_state()
        del state["plan"]
        page = self.html(state)
        self.assertIn("Quota burn rate", page)
        self.assertNotIn('<svg class="chart', page)

    def test_stale_sections_errors_and_notes_show(self):
        state = sample_state()
        state["stale"] = ["pools"]
        page = self.html(state)
        self.assertIn("lanes: boom", page)
        self.assertIn('class="stale"', page)
        self.assertIn("idle hours here are lost for good", page)

    def test_an_empty_state_still_renders_the_page(self):
        page = dashboard.render_html(
            {"generated": NOW_ISO, "errors": [], "stale": [], "pools": []},
            UTC)
        self.assertIn('id="ops"', page)

    def test_times_are_in_the_given_zone(self):
        pacific = datetime.timezone(datetime.timedelta(hours=-7), "PDT")
        self.assertIn("PDT", dashboard.render_html(sample_state(), pacific))


class MainTest(Fixture):

    def run_main(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = dashboard.main(list(argv), stdout=out, stderr=err,
                              env=self.env)
        return code, out.getvalue(), err.getvalue()

    def test_the_script_run_directly_collects_the_plan(self):
        # Run as the script, the plan section must still be collected.
        self.ledger_file(ledger_text())
        self.plan_file("README.md", "# Plan\n\n## Queue\n\n"
                       "0. 25.1 a step. Queued.\n")
        environ = {
            "PATH": "",
            "HOME": self.root,
            "DCFS_DASHBOARD_DIR": self.dash,
            "DCFS_MAIN_REPO": self.main_repo,
            "DCFS_POOLS": self.pools_path,
            "DCFS_MODEL_CHAINS": self.chains_path,
        }
        done = subprocess.run(
            [sys.executable, "-I", dashboard.__file__, "refresh"],
            env=environ, capture_output=True, text=True, check=False)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertNotIn("Traceback", done.stderr)
        state = self.state()
        self.assertNotIn("plan", state["stale"])
        self.assertEqual(state["plan"]["forecast"]["queue_steps"], 1)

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

    def test_refresh_also_writes_the_page(self):
        self.run_main("refresh")
        with open(os.path.join(self.dash, "index.html"),
                  encoding="utf-8") as f:
            page = f.read()
        self.assertIn('<section id="ops">', page)
        self.assertIn(NOW_ISO, page)

    def test_a_kept_section_in_an_older_shape_does_not_kill_the_refresh(self):
        # docs/plan/followups/ is not in the tree, so the collector fails and
        # `followups` is kept as an earlier slice wrote it, in a shape this
        # renderer no longer reads.
        self.write(os.path.join(self.dash, "state.json"), json.dumps({
            "followups": {"open": [{"id": "F1"}]}}))
        code, _, err = self.run_main("refresh")
        self.assertEqual(code, 0)
        self.assertIn("index.html", err)
        self.assertEqual(self.state()["generated"], NOW_ISO)

    def test_a_page_that_cannot_be_written_fails_the_refresh(self):
        os.makedirs(os.path.join(self.dash, "index.html"))
        code, _, err = self.run_main("refresh")
        self.assertEqual(code, 1)
        self.assertIn("index.html", err)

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
