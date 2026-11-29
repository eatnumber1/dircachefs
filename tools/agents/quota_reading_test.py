# SPDX-License-Identifier: MIT
"""Tests for quota_reading, run against fake meters (no claude, no agy)."""

import io
import json
import os
import subprocess
import tempfile
import unittest

import dashboard_lanes
import quota_reading

CLAUDE_PANEL = (
    "Currentsession\n"
    "1%used\n"
    "Resets10:40pm(America/Los_Angeles)\n"
    "Currentweek(allmodels)\n"
    "57%used\n"
    "ResetsOct23,1am(America/Los_Angeles)\n"
)
AGY_PANEL = (
    "Gemini Models\tWeekly Limit Remaining\t42%\t2026-10-24T03:07:32Z\n"
    "Gemini Models\tFive Hour Limit Remaining\t56%\t2026-10-18T03:38:16Z\n"
    "Claude and GPT models\tWeekly Limit Remaining\t44%\t"
    "2026-10-24T19:55:29Z\n"
    "Claude and GPT models\tFive Hour Limit Remaining\t0%\t"
    "2026-10-18T02:20:58Z\n"
)
CODEX_PANEL = json.dumps({
    "plan_type": "plus",
    "allowed": True,
    "limit_reached": False,
    "windows": {
        "primary": {
            "label": "five-hour",
            "used_percent": 12.5,
            "window_seconds": 18000,
            "resets_at": "2026-10-17T20:00:00Z",
        },
        "secondary": {
            "label": "week",
            "used_percent": 34.0,
            "window_seconds": 604800,
            "resets_at": "2026-10-24T15:00:00Z",
        },
    },
})
GO_PANEL = (
    "five-hour  12.3% used  resets 2026-10-17T20:00:00Z\n"
    "week       45.6% used  resets 2026-10-24T15:00:00Z\n"
    "month      78.9% used  resets 2026-11-01T00:00:00Z\n"
)

CLOUDFLARE_PANEL = "daily  25.0% used  resets 2026-11-03T00:00:00Z\n"

MINIMAX_PANEL = (
    "five-hour  1.0% used  resets 2026-11-04T08:56:09Z\n"
    "week  4.0% used  resets 2026-11-11T03:56:09Z\n"
)

CONSOLE_PANEL = (
    "month  12.5% used  resets 2026-12-10T00:00:00Z\n"
    "promotional $175.00 left of $200.00; purchased $15.37 (recorded, never "
    "spent toward); source Console prepaid/credits, read "
    "2026-11-08T04:28:27Z\n"
    "window 2026-11-07T01:46:14Z to 2026-12-10T00:00:00Z; recorded\n")
OLLAMA_PANEL = "month  25.0% used  resets 2026-12-04T17:17:55Z\n"


class MeterFixture(unittest.TestCase):
    """Fake meters behind the Env's runner; each is its text or a failure."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dashboard = os.path.join(tmp.name, "dashboard")
        self.env = dashboard_lanes.Env.from_environ({
            "HOME": tmp.name,
            "DCFS_DASHBOARD_DIR": self.dashboard,
        })
        self.env.now = lambda: "2026-10-17T15:00:00Z"
        self.env.stderr = io.StringIO()
        self.claude = CLAUDE_PANEL
        self.agy = AGY_PANEL
        self.codex = CODEX_PANEL
        self.go = GO_PANEL
        self.cloudflare = CLOUDFLARE_PANEL
        self.minimax = MINIMAX_PANEL
        self.ollama = OLLAMA_PANEL
        self.console = CONSOLE_PANEL
        self.env.runner = self.runner

    def runner(self, cmd, **kwargs):
        """The meter named by cmd: its text, or the failure it is set to."""
        if cmd == ["python3", "-I", "tools/agents/codex_meter.py", "--json"]:
            text = self.codex
        elif cmd == ["python3", "-I", "tools/agents/opencode_go.py"]:
            text = self.go
        elif cmd == ["python3", "-I", "tools/agents/cloudflare_meter.py"]:
            text = self.cloudflare
        elif cmd == ["python3", "-I", "tools/agents/minimax_meter.py"]:
            text = self.minimax
        elif cmd == ["python3", "-I", "tools/agents/ollama_meter.py"]:
            text = self.ollama
        elif cmd == ["python3", "-I", "tools/agents/console_balance.py",
                     "read", "--record"]:
            text = self.console
        elif cmd[0] == "python3":
            text = self.claude
        else:
            text = self.agy
        if isinstance(text, Exception):
            raise text
        return subprocess.CompletedProcess(cmd, 0, stdout=text, stderr="")


class QuotaReadingTest(MeterFixture):

    def read(self):
        lines, complete = quota_reading.read_quota(self.env)
        return "\n".join(lines), complete

    def test_prints_both_meters_together(self):
        text, complete = self.read()

        self.assertTrue(complete)
        self.assertIn("Claude week: 57% used, resets 2026-10-23T08:00:00Z",
                      text)
        self.assertIn(
            "Gemini week: 58% used, resets 2026-10-24T03:07:32Z", text)
        self.assertIn(
            "ChatGPT Plus five-hour: 12.5% used, "
            "resets 2026-10-17T20:00:00Z", text)
        self.assertIn(
            "ChatGPT Plus week: 34% used, resets 2026-10-24T15:00:00Z",
            text)
        self.assertIn(
            "OpenCode Go five-hour: 12.3% used, "
            "resets 2026-10-17T20:00:00Z", text)
        self.assertIn(
            "OpenCode Go week: 45.6% used, resets 2026-10-24T15:00:00Z",
            text)
        self.assertIn(
            "OpenCode Go month: 78.9% used, resets 2026-11-01T00:00:00Z",
            text)
        self.assertIn(
            "Cloudflare Workers AI daily: 25% used, "
            "resets 2026-11-03T00:00:00Z", text)
        self.assertIn(
            "MiniMax five-hour: 1% used, resets 2026-11-04T08:56:09Z", text)
        self.assertIn(
            "MiniMax week: 4% used, resets 2026-11-11T03:56:09Z", text)
        self.assertIn(
            "Ollama Pro month: 25% used, resets 2026-12-04T17:17:55Z", text)
        self.assertIn(
            "Anthropic API credit: 12.5% used, resets 2026-12-10T00:00:00Z",
            text)
        self.assertNotIn("unreadable", text)

    def test_a_meter_no_pool_names_is_neither_run_nor_printed(self):
        # F1234: a meter no pool of pools.toml names reads no pool, so a
        # line of it would say "unreadable" of a pool nobody has.
        config = os.path.join(os.path.dirname(self.dashboard), ".config",
                              "dcfs")
        os.makedirs(config)
        with open(os.path.join(config, "pools.toml"), "w",
                  encoding="utf-8") as f:
            for meter in ("claude_usage", "agy", "codex", "opencode_go",
                          "cloudflare", "minimax", "console_balance"):
                f.write('[[pool]]\nname = "%s pool"\nmeter = "%s"\n\n'
                        % (meter, meter))
        calls = []
        runner = self.env.runner

        def recording(cmd, **kwargs):
            calls.append(cmd)
            return runner(cmd, **kwargs)
        self.env.runner = recording

        text, complete = self.read()

        self.assertTrue(complete)
        self.assertNotIn("Ollama", text)
        self.assertNotIn(["python3", "-I", "tools/agents/ollama_meter.py"],
                         calls)
        self.assertIn("Claude week: 57% used", text)

    def test_marks_claude_unreadable_when_its_meter_fails(self):
        self.claude = subprocess.TimeoutExpired(["claude_usage"], 90)

        text, complete = self.read()

        self.assertFalse(complete)
        self.assertIn("Claude week: unreadable", text)
        self.assertIn("Claude session: unreadable", text)
        self.assertIn("Gemini week: 58% used", text)

    def test_a_panel_without_the_week_is_unreadable_not_zero(self):
        self.claude = "Currentweek(allmodels)\nRefreshing...\n"

        text, complete = self.read()

        self.assertFalse(complete)
        self.assertIn("Claude week: unreadable", text)
        self.assertNotIn("Claude week: 0%", text)

    def test_marks_agy_unreadable_when_it_is_not_installed(self):
        self.agy = FileNotFoundError("agy")

        text, complete = self.read()

        self.assertFalse(complete)
        self.assertIn("Gemini week: unreadable", text)
        self.assertIn("Claude week: 57% used", text)

    def test_marks_only_the_agy_pools_missing_from_its_panel(self):
        self.agy = "".join(AGY_PANEL.splitlines(keepends=True)[:3])

        text, complete = self.read()

        self.assertFalse(complete)
        self.assertIn("agy Claude/GPT five-hour: unreadable", text)
        self.assertIn("agy Claude/GPT week: 56% used", text)

    def test_marks_plus_unreadable_when_its_meter_fails(self):
        self.codex = subprocess.CalledProcessError(
            1, "python3 -I tools/agents/codex_meter.py --json")

        text, complete = self.read()

        self.assertFalse(complete)
        self.assertIn("ChatGPT Plus five-hour: unreadable", text)
        self.assertIn("ChatGPT Plus week: unreadable", text)
        self.assertIn("OpenCode Go week: 45.6% used", text)
        self.assertIn("Claude week: 57% used", text)

    def test_marks_plus_unreadable_when_its_panel_has_null_windows(self):
        # A well-formed JSON object the parser cannot use (null
        # windows) raises TypeError: the pools are unreadable, with
        # the reason on stderr.
        self.codex = json.dumps({"windows": None})

        text, complete = self.read()

        self.assertFalse(complete)
        self.assertIn("ChatGPT Plus five-hour: unreadable", text)
        self.assertIn("ChatGPT Plus week: unreadable", text)
        self.assertIn("OpenCode Go week: 45.6% used", text)
        self.assertIn("quota_reading: unparseable meter",
                      self.env.stderr.getvalue())

    def test_marks_cloudflare_unreadable_when_its_meter_fails(self):
        self.cloudflare = subprocess.CalledProcessError(
            1, "python3 -I tools/agents/cloudflare_meter.py")

        text, complete = self.read()

        self.assertFalse(complete)
        self.assertIn("Cloudflare Workers AI daily: unreadable", text)
        self.assertIn("OpenCode Go week: 45.6% used", text)

    def test_marks_minimax_unreadable_when_its_meter_fails(self):
        self.minimax = subprocess.CalledProcessError(
            1, "python3 -I tools/agents/minimax_meter.py")

        text, complete = self.read()

        self.assertFalse(complete)
        self.assertIn("MiniMax five-hour: unreadable", text)
        self.assertIn("MiniMax week: unreadable", text)
        self.assertIn("Cloudflare Workers AI daily: 25% used", text)

    def test_marks_ollama_unreadable_when_its_meter_fails(self):
        self.ollama = subprocess.CalledProcessError(
            1, "python3 -I tools/agents/ollama_meter.py")

        text, complete = self.read()

        self.assertFalse(complete)
        self.assertIn("Ollama Pro month: unreadable", text)
        self.assertIn("MiniMax week: 4% used", text)

    def test_marks_the_api_credit_unreadable_when_the_console_fails(self):
        self.console = subprocess.CalledProcessError(
            2, "python3 -I tools/agents/console_balance.py")

        text, complete = self.read()

        self.assertFalse(complete)
        self.assertIn("Anthropic API credit: unreadable", text)
        self.assertIn("Ollama Pro month: 25% used", text)

    def test_marks_cloudflare_unreadable_on_a_bad_line(self):
        self.cloudflare = "daily  lots used\n"

        text, complete = self.read()

        self.assertFalse(complete)
        self.assertIn("Cloudflare Workers AI daily: unreadable", text)
        self.assertIn("OpenCode Go week: 45.6% used", text)
        self.assertIn("quota_reading: unparseable meter",
                      self.env.stderr.getvalue())

    def test_marks_go_unreadable_when_its_meter_fails(self):
        self.go = subprocess.CalledProcessError(
            1, "python3 -I tools/agents/opencode_go.py")

        text, complete = self.read()

        self.assertFalse(complete)
        self.assertIn("OpenCode Go five-hour: unreadable", text)
        self.assertIn("OpenCode Go week: unreadable", text)
        self.assertIn("OpenCode Go month: unreadable", text)
        self.assertIn("ChatGPT Plus week: 34% used", text)

    def test_marks_go_unreadable_when_its_panel_has_no_window_lines(self):
        # The meter exits 0 but prints no window lines (empty, or a
        # changed format): the pools are unreadable, with the reason
        # on stderr.
        self.go = ""

        text, complete = self.read()

        self.assertFalse(complete)
        self.assertIn("OpenCode Go five-hour: unreadable", text)
        self.assertIn("OpenCode Go week: unreadable", text)
        self.assertIn("OpenCode Go month: unreadable", text)
        self.assertIn("ChatGPT Plus week: 34% used", text)
        self.assertIn("quota_reading: unparseable meter",
                      self.env.stderr.getvalue())

    def test_not_started_go_window_prints_not_started(self):
        self.go = ("five-hour   0.0% used  not started\n"
                   "week       45.6% used  resets 2026-10-24T15:00:00Z\n"
                   "month      78.9% used  resets 2026-11-01T00:00:00Z\n")

        text, complete = self.read()

        self.assertTrue(complete)
        self.assertIn("OpenCode Go five-hour: 0% used, not started", text)
        self.assertNotIn("resets None", text)

    def test_disabled_agy_window_prints_disabled_and_is_complete(self):
        self.agy = AGY_PANEL.replace(
            "Claude and GPT models\tFive Hour Limit Remaining\t0%\t"
            "2026-10-18T02:20:58Z\n",
            "Claude and GPT models\tFive Hour Limit Remaining\tdisabled\n")

        text, complete = self.read()

        self.assertTrue(complete)
        self.assertIn("agy Claude/GPT five-hour: disabled", text)
        self.assertNotIn("unreadable", text)

    def test_reads_only_and_writes_no_dashboard_file(self):
        self.read()

        self.assertFalse(os.path.exists(self.dashboard))


class MainTest(MeterFixture):

    def run_main(self):
        out = io.StringIO()
        status = quota_reading.main([], env=self.env, stdout=out)
        return status, out.getvalue()

    def test_exits_0_when_every_meter_was_read(self):
        status, out = self.run_main()

        self.assertEqual(status, 0)
        self.assertIn("Claude week: 57% used", out)

    def test_exits_1_when_a_meter_was_not(self):
        self.agy = FileNotFoundError("agy")

        status, out = self.run_main()

        self.assertEqual(status, 1)
        self.assertIn("Gemini week: unreadable", out)


if __name__ == "__main__":
    unittest.main()
