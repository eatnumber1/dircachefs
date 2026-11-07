# SPDX-License-Identifier: MIT
"""Tests for agent_guard: the PreToolUse hook that makes a subagent of
Claude Code's Agent tool pass admission before it draws the Claude pools."""

import datetime
import io
import json
import os
import tempfile
import unittest

import admission
import agent_guard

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


def run(stdin, admit, project=None):
    err, out = io.StringIO(), io.StringIO()
    environ = {"CLAUDE_PROJECT_DIR": project} if project else {}
    code = agent_guard.main(io.StringIO(stdin), err, environ, out, admit)
    return code, err.getvalue(), out.getvalue()


class DecisionTest(unittest.TestCase):

    def test_a_tool_that_is_not_agent_is_not_asked(self):
        admit = answering()

        code, err, _ = run(hook(tool="Bash", command="ls"), admit)

        self.assertEqual((code, err, admit.calls), (0, "", []))

    def test_an_admitted_subagent_runs_silently(self):
        admit = answering()

        code, err, out = run(hook(model="opus", subagent_type="x"), admit)

        self.assertEqual((code, err, out), (0, "", ""))
        argv = admit.calls[0]
        self.assertEqual(argv[:5], ["check", "--model", "opus",
                                    "--priority", "3"])
        self.assertNotIn("--deciding", argv)

    def test_a_refusal_is_exit_two_with_the_reason(self):
        admit = answering(
            code=2, out="", err="admission: Claude week budget is 0.44")

        code, err, _ = run(hook(model="opus"), admit)

        self.assertEqual(code, 2)
        self.assertIn("Claude week budget is 0.44", err)
        self.assertIn("agent_guard", err)

    def test_a_reviewer_is_deciding_with_the_first_priority(self):
        for kind in ("dcfs-reviewer", "dcfs-style-reviewer"):
            admit = answering()

            run(hook(subagent_type=kind, model="opus"), admit)

            argv = admit.calls[0]
            self.assertIn("--deciding", argv, kind)
            self.assertEqual(argv[argv.index("--priority") + 1], "1", kind)

    def test_the_definitions_model_is_used_when_none_is_given(self):
        with tempfile.TemporaryDirectory() as project:
            os.makedirs(os.path.join(project, ".claude", "agents"))
            with open(os.path.join(project, ".claude", "agents", "w.md"), "w",
                      encoding="utf-8") as f:
                f.write("---\nname: w\nmodel: sonnet\n---\nbody\n")
            admit = answering()

            run(hook(subagent_type="w"), admit, project)

        self.assertEqual(admit.calls[0][2], "sonnet")

    def test_an_unknown_model_is_judged_as_claude(self):
        for tool_input in ({}, {"subagent_type": "no-such-agent"},
                           {"subagent_type": "../../etc/passwd"}):
            admit = answering()

            run(hook(**tool_input), admit, "/nonexistent")

            self.assertEqual(admit.calls[0][2], "claude", tool_input)

    def test_no_answer_from_admission_refuses(self):
        for admit in (answering(out="nothing useful\n"),
                      answering(code=1, out="", err=""),
                      lambda argv: 1 / 0):
            code, err, _ = run(hook(model="opus"), admit)

            self.assertEqual(code, 2)
            self.assertIn("no answer", err)

    def test_an_unreadable_hook_input_is_allowed(self):
        admit = answering()

        code, err, _ = run("not json", admit)

        self.assertEqual((code, admit.calls), (0, []))
        self.assertIn("allowing", err)


class AdmissionTest(unittest.TestCase):
    """The hook over the real admission.py, with a pool and a history."""

    def admit(self, used_now):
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
                for h in (6, 3, 0)]
        with open(history, "w", encoding="utf-8") as f:
            json.dump(rows, f)

        def admit(argv):
            out, err = io.StringIO(), io.StringIO()
            code = admission.main(
                argv + ["--pools", pools, "--history", history,
                        "--now", NOW.strftime("%Y-%m-%dT%H:%M:%SZ")],
                out, err)
            return code, out.getvalue(), err.getvalue()
        return admit

    def test_a_fast_burn_refuses_an_ordinary_subagent_not_a_deciding_one(self):
        admit = self.admit(used_now=60)

        ordinary, err, _ = run(hook(model="opus"), admit)
        deciding, _, _ = run(
            hook(model="opus", subagent_type="dcfs-reviewer"), admit)

        self.assertEqual(ordinary, 2)
        self.assertIn("Claude week", err)
        self.assertEqual(deciding, 0)

    def test_a_pool_at_the_ceiling_refuses_a_deciding_subagent_too(self):
        admit = self.admit(used_now=99)

        code, err, _ = run(
            hook(model="opus", subagent_type="dcfs-reviewer"), admit)

        self.assertEqual(code, 2)
        self.assertIn("Claude week", err)


if __name__ == "__main__":
    unittest.main()
