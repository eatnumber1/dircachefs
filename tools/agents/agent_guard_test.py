# SPDX-License-Identifier: MIT
"""Tests for agent_guard (F531): the PreToolUse hook that makes a subagent of
Claude Code's Agent tool pass admission before it draws the Claude pools."""

import datetime
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import admission
import agent_guard

REAL = {}
NOW = datetime.datetime(2026, 11, 7, 20, 0, 0, tzinfo=datetime.timezone.utc)


def hook(tool="Agent", **tool_input):
    return json.dumps({"tool_name": tool, "tool_input": tool_input})


def answering(code=0, out=None, err=""):
    """A stand-in for admission.main that records its argv."""
    calls = []

    def admit(argv):
        calls.append(argv)
        model = argv[argv.index("--model") + 1]
        text = "admitted: %s\n" % model if out is None else out
        return code, text, err

    admit.calls = calls
    return admit


def run(stdin, admit):
    err = io.StringIO()
    code = agent_guard.main(io.StringIO(stdin), err, admit)
    return code, err.getvalue()


class DecisionTest(unittest.TestCase):

    def test_a_tool_that_is_not_agent_is_not_asked(self):
        admit = answering()

        code, err = run(hook(tool="Bash", command="ls"), admit)

        self.assertEqual((code, err, admit.calls), (0, "", []))

    def test_an_admitted_subagent_runs_silently(self):
        admit = answering()

        code, err = run(hook(model="opus", subagent_type="x"), admit)

        self.assertEqual((code, err), (0, ""))
        argv = admit.calls[0]
        self.assertEqual(argv[:5], ["check", "--model", "claude",
                                    "--priority", "3"])
        self.assertNotIn("--deciding", argv)

    def test_a_refusal_is_exit_two_with_the_reason(self):
        admit = answering(
            code=2, out="", err="admission: Claude week budget is 0.44")

        code, err = run(hook(model="opus"), admit)

        self.assertEqual(code, 2)
        self.assertIn("Claude week budget is 0.44", err)
        self.assertIn("agent_guard", err)

    def test_the_quota_architects_subagents_are_not_asked(self):
        # russ, 2026-11-29: "When I said to use subagents I meant native
        # Claude ones outside of admission."
        admit = answering(code=1, out="", err="admission: over its line")
        (session,) = agent_guard.UNJUDGED_SESSIONS
        mine = json.dumps({"tool_name": "Agent", "session_id": session,
                           "tool_input": {"model": "opus"}})
        other = json.dumps({"tool_name": "Agent", "session_id": "another",
                            "tool_input": {"model": "opus"}})

        self.assertEqual(run(mine, admit), (0, ""))
        self.assertEqual(admit.calls, [])
        self.assertEqual(run(other, admit)[0], 2)

    def test_a_reviewer_is_deciding_with_the_first_priority(self):
        for kind in ("dcfs-reviewer", "dcfs-style-reviewer"):
            admit = answering()

            run(hook(subagent_type=kind, model="opus"), admit)

            argv = admit.calls[0]
            self.assertIn("--deciding", argv, kind)
            self.assertEqual(argv[argv.index("--priority") + 1], "1", kind)

    def test_every_subagent_is_judged_as_claude(self):
        # The Agent tool starts Claude Code subagents only, so the model
        # a call names (an alias, a quoted or full id, "inherit") changes
        # nothing about the pools it draws.
        for tool_input in ({}, {"model": "opus"}, {"model": "inherit"},
                           {"model": "claude-haiku-5-5"},
                           {"subagent_type": "no-such-agent"}):
            admit = answering()

            run(hook(**tool_input), admit)

            self.assertEqual(admit.calls[0][:3], ["check", "--model",
                                                  "claude"], tool_input)

    def test_no_answer_from_admission_refuses(self):
        for admit in (answering(out="nothing useful\n"),
                      answering(code=1, out="", err=""),
                      lambda argv: 1 / 0):
            code, err = run(hook(model="opus"), admit)

            self.assertEqual(code, 2)
            self.assertIn("no answer", err)

    def test_a_failure_to_answer_says_the_hook_fails_closed(self):
        code, err = run(hook(model="opus"), lambda argv: 1 / 0)

        self.assertEqual(code, 2)
        self.assertIn("failing closed", err)
        self.assertIn("ZeroDivisionError", err)

    def test_an_admission_that_cannot_be_imported_refuses(self):
        with mock.patch.dict(sys.modules, {"admission": None}):
            err = io.StringIO()

            code = agent_guard.main(
                io.StringIO(hook(model="opus")), err)

        self.assertEqual(code, 2)
        self.assertIn("no answer", err.getvalue())

    def test_an_unreadable_hook_input_is_refused_as_no_answer(self):
        for text in ("not json", "[]", '{"tool_name": "Agent"}',
                     '{"tool_name": "Agent", "tool_input": 3}'):
            admit = answering()

            code, err = run(text, admit)

            self.assertEqual((code, admit.calls), (2, []), text)
            self.assertIn("failing closed", err, text)

    def test_a_refusal_with_a_reason_passes_the_reason_through(self):
        admit = answering(code=2, out="", err="admission: Claude week is full")

        code, err = run(hook(model="opus"), admit)

        self.assertEqual(code, 2)
        self.assertIn("Claude week is full", err)
        self.assertNotIn("failing closed", err)

    def test_the_cause_of_a_crash_is_in_the_reason(self):
        def crash(argv):
            raise OSError("pools file unreadable")

        _, err = run(hook(model="opus"), crash)

        self.assertIn("OSError: pools file unreadable", err)


class AdmissionTest(unittest.TestCase):
    """The hook over the real admission.py, with a pool and a history."""

    def admit(self, used_now, readings=3):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        pools = os.path.join(tmp.name, "pools.toml")
        with open(pools, "w", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "Claude week"\nkind = "weekly"\n'
                    'target = 95\nproviders = ["claude"]\n')
        history = os.path.join(tmp.name, "history.json")
        resets = (NOW + datetime.timedelta(hours=48)).strftime(
            "%Y-%m-%dT%H:%M:%SZ")
        rows = [{"pool": "Claude week", "resets": resets,
                 "when": (NOW - datetime.timedelta(hours=h)).strftime(
                     "%Y-%m-%dT%H:%M:%SZ"),
                 "used_pct": used_now - (h * 2 if h else 0)}
                for h in (6, 3, 0)[:readings]]
        with open(history, "w", encoding="utf-8") as f:
            json.dump(rows, f)

        def admit(argv):
            out, err = io.StringIO(), io.StringIO()
            code = admission.main(
                argv + ["--pools", pools, "--history", history,
                        "--cost-bound-points", "0", "--reservations",
                        os.path.join(tmp.name, "reservations.json"),
                        "--now", NOW.strftime("%Y-%m-%dT%H:%M:%SZ")],
                out, err)
            return code, out.getvalue(), err.getvalue()
        return admit

    def test_a_fast_burn_alone_refuses_no_subagent(self):
        # F941 (Main 370/379): burn is not evidence that preferred work is
        # displaced before expiry, so a pool below its ceiling admits both.
        admit = self.admit(used_now=60)

        ordinary, err = run(hook(model="opus"), admit)
        deciding, _ = run(
            hook(model="opus", subagent_type="dcfs-reviewer"), admit)

        self.assertEqual(ordinary, 0, err)
        self.assertEqual(deciding, 0)

    def test_a_pool_at_the_ceiling_refuses_a_deciding_subagent_too(self):
        admit = self.admit(used_now=99)

        code, err = run(
            hook(model="opus", subagent_type="dcfs-reviewer"), admit)

        self.assertEqual(code, 2)
        self.assertIn("Claude week", err)



class SettingsTest(unittest.TestCase):
    """The hook is registered, and a failure of it blocks the call."""

    def test_the_agent_hook_blocks_the_call_when_it_fails(self):
        # onFailure "block" (Claude Code 2.1.295+, the hooks reference,
        # "Block the action when a hook fails"): without it a crash or a
        # timeout lets the subagent start.
        with open(os.path.join(REAL["root"], ".claude", "settings.json"),
                  encoding="utf-8") as f:
            groups = json.load(f)["hooks"]["PreToolUse"]

        ours = [h for g in groups if g["matcher"] == "Agent"
                for h in g["hooks"] if "agent_guard.py" in h["command"]]

        self.assertEqual(len(ours), 1)
        self.assertEqual(ours[0].get("onFailure"), "block")
        self.assertLessEqual(ours[0]["timeout"], 10)


class CommandTest(unittest.TestCase):
    """The command settings.json runs, `python3 -I agent_guard.py`."""

    def command(self, stdin, pools):
        with tempfile.TemporaryDirectory() as home:
            os.makedirs(os.path.join(home, ".config", "dcfs"))
            with open(os.path.join(home, ".config", "dcfs", "pools.toml"),
                      "w", encoding="utf-8") as f:
                f.write(pools)
            script = os.path.join(
                os.path.dirname(os.path.abspath(agent_guard.__file__)),
                "agent_guard.py")
            return subprocess.run(
                [sys.executable, "-I", script], input=stdin, text=True,
                capture_output=True, check=False,
                env={"HOME": home, "PATH": os.environ.get("PATH", "")})


    def test_no_pool_for_claude_admits_in_the_real_command(self):
        done = self.command(hook(model="opus"), "")

        self.assertEqual((done.returncode, done.stderr), (0, ""))


def main():
    rest = []
    for arg in sys.argv[1:]:
        if arg.startswith("anchor="):
            REAL["root"] = os.path.dirname(
                os.path.realpath(arg[len("anchor="):]))
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
