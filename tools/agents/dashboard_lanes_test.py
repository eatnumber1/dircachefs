# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for dashboard_lanes: hook events to the lanes file.

Every test runs on temporary directories standing in for the dashboard
directory, the lanes root, the agent definitions and /proc.
"""

import datetime
import fcntl
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import types
import unittest
from unittest import mock
import urllib.error

import api_audit
import console_balance
import dashboard_lanes
import ollama_meter

TESTDATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "testdata")


def read_fixture(path):
    """Returns the text of path, or of the testdata file of that name."""
    if not os.path.isabs(path):
        path = os.path.join(TESTDATA, path)
    with open(path, encoding="utf-8") as f:
        return f.read()


AGENT_DEF = (
    "---\nname: dcfs-implementer\nmodel: sonnet\neffort: medium\n---\nbody\n"
)


class Fixture(unittest.TestCase):
    """Not a test case by itself: the temp directories the tests share."""

    def setUp(self):
        # Not under TMPDIR: a worker's is inside its lane, and a path in a
        # lane changes what the hooks do (F238).
        tmp = tempfile.TemporaryDirectory(dir="/tmp")
        self.addCleanup(tmp.cleanup)
        root = tmp.name
        self.dash = os.path.join(root, "dash")
        self.lanes = os.path.join(root, "lanes")
        self.agents = os.path.join(root, "agents")
        self.proc = os.path.join(root, "proc")
        for d in (self.lanes, self.agents, self.proc):
            os.makedirs(d)
        self.write(os.path.join(self.agents, "dcfs-implementer.md"), AGENT_DEF)
        self.write(os.path.join(self.agents, "dcfs-reviewer.md"),
                   "---\nname: dcfs-reviewer\nmodel: opus\neffort: high\n"
                   "---\nbody\n")
        self.make_lane(1, "step-25.9b")
        self.make_lane(2, "main")
        self.main_repo = os.path.join(root, "dircachefs")
        os.makedirs(self.main_repo)
        subprocess.check_call(
            ["git", "init", "-q", "-b", "main"], cwd=self.main_repo)
        subprocess.check_call(
            ["git", "config", "user.email", "test@example.com"],
            cwd=self.main_repo)
        subprocess.check_call(
            ["git", "config", "user.name", "test"], cwd=self.main_repo)
        self.write(os.path.join(self.main_repo, "README.md"), "hello\n")
        subprocess.check_call(["git", "add", "."], cwd=self.main_repo)
        subprocess.check_call(
            ["git", "commit", "-q", "-m", "init"], cwd=self.main_repo)
        self.env = dashboard_lanes.Env(
            dashboard_dir=self.dash,
            lanes_root=self.lanes,
            agents_dir=self.agents,
            proc_root=self.proc,
            main_repo=self.main_repo,
            launcher=lambda cmd, **kwargs: None,
            projects_dir=os.path.join(root, "projects"),
        )

    def write(self, path, text):
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)

    def commit_file(self, relpath, text):
        full = os.path.join(self.main_repo, relpath)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        self.write(full, text)
        subprocess.check_call(["git", "add", relpath], cwd=self.main_repo)
        subprocess.check_call(
            ["git", "commit", "-q", "-m", "add %s" % relpath],
            cwd=self.main_repo)

    def make_lane(self, n, branch):
        lane = os.path.join(self.lanes, "lane-%d" % n)
        os.makedirs(lane)
        # A linked worktree: .git is a file naming the git directory.
        gitdir = os.path.join(self.lanes, "gitdir-%d" % n)
        os.makedirs(gitdir)
        head = "ref: refs/heads/%s\n" % branch
        self.write(os.path.join(gitdir, "HEAD"), head)
        self.write(os.path.join(lane, ".git"), "gitdir: %s\n" % gitdir)

    def make_agy(self, pid, lane, args):
        d = os.path.join(self.proc, str(pid))
        os.makedirs(d)
        os.symlink(os.path.join(self.lanes, lane), os.path.join(d, "cwd"))
        argv = ["/usr/bin/agy"] + args
        with open(os.path.join(d, "cmdline"), "wb") as f:
            f.write(b"\0".join(a.encode() for a in argv) + b"\0")

    def run_hook(self, sub, payload):
        out, err = io.StringIO(), io.StringIO()
        text = payload if isinstance(payload, str) else json.dumps(payload)
        code = dashboard_lanes.main(
            [sub], stdin=io.StringIO(text), stdout=out, stderr=err, env=self.env
        )
        self.assertEqual(code, 0)
        return out.getvalue(), err.getvalue()

    def rows(self):
        with open(os.path.join(self.dash, "lanes.json"),
                  encoding="utf-8") as f:
            return {r["lane"]: r for r in json.load(f)}

    def sloc_rows(self):
        with open(os.path.join(self.dash, "sloc.json"),
                  encoding="utf-8") as f:
            return json.load(f)

    def launch(self, agent_id="a1", status="async_launched", **extra):
        prompt = extra.pop("prompt", "in ~/Sources/dircachefs-lanes/lane-2")
        tool_input = {
            "prompt": prompt,
            "description": "do thing",
            "subagent_type": "dcfs-implementer",
        }
        tool_input.update(extra)
        return self.run_hook("post-agent", {
            "tool_input": tool_input,
            "tool_response": {"status": status, "agentId": agent_id},
        })


class PostAgentTest(Fixture):

    def test_launch_then_stop_round_trip(self):
        out, _ = self.launch()
        self.assertEqual(out, "")
        row = self.rows()["lane-2"]
        self.assertEqual(row["state"], "running")
        self.assertEqual(row["agent"], "dcfs-implementer")
        self.assertEqual(row["model"], "sonnet")
        self.assertEqual(row["effort"], "medium")
        self.assertEqual(row["step"], "main")  # any branch names the step
        out, _ = self.run_hook("subagent-stop", {"agent_id": "a1"})
        self.assertEqual(out, "")
        row = self.rows()["lane-2"]
        self.assertEqual(row["state"], "idle")
        self.assertEqual(row["agent"], "")

    def test_launch_does_not_ask_for_an_upload(self):
        # The lanes table changed (a fresh launch), but the hook no longer
        # asks Main to upload it: there is no upload to ask for.
        out, _ = self.launch()
        self.assertEqual(out, "")

    def test_orchestrator_row_and_idle_lanes(self):
        self.launch()
        rows = self.rows()
        self.assertEqual(rows["orchestrator"]["model"], "Claude Opus 5.5")
        self.assertEqual(rows["lane-1"]["state"], "idle")
        self.assertEqual(
            list(rows), ["orchestrator", "lane-1", "lane-2"])

    def test_missing_lanes_root_gives_no_lane_rows(self):
        shutil.rmtree(self.lanes)
        self.launch()
        self.assertEqual(list(self.rows()), ["orchestrator"])

    def test_two_agents_on_one_lane_share_its_row(self):
        self.launch()
        self.launch(agent_id="a2", subagent_type="dcfs-reviewer")
        row = self.rows()["lane-2"]
        self.assertEqual(row["state"], "running")
        self.assertEqual(row["step"], "main")
        self.assertEqual(row["agent"], "dcfs-implementer, dcfs-reviewer")
        self.assertEqual(row["model"], "sonnet, opus")
        self.assertEqual(row["effort"], "medium, high")

    def test_stopping_one_of_two_shows_the_rest(self):
        self.launch()
        self.launch(agent_id="a2", subagent_type="dcfs-reviewer")
        self.run_hook("subagent-stop", {"agent_id": "a1"})
        row = self.rows()["lane-2"]
        self.assertEqual(row["state"], "running")
        self.assertEqual(row["agent"], "dcfs-reviewer")
        self.assertEqual((row["model"], row["effort"]), ("opus", "high"))

    def test_orchestrator_config(self):
        os.makedirs(self.dash)
        self.write(os.path.join(self.dash, "config.json"),
                   '{"model": "M", "effort": "E"}')
        self.launch()
        self.assertEqual(self.rows()["orchestrator"]["model"], "M")
        self.assertEqual(self.rows()["orchestrator"]["effort"], "E")

    def test_subagent_originated_call_is_ignored(self):
        out, err = self.run_hook("post-agent", {
            "agent_id": "parent",
            "tool_input": {"prompt": "x", "description": "d",
                           "subagent_type": "dcfs-implementer"},
            "tool_response": {"status": "async_launched", "agentId": "a1"},
        })
        self.assertEqual((out, err), ("", ""))
        self.assertFalse(os.path.exists(os.path.join(self.dash, "lanes.json")))

    def test_foreground_completion_records_nothing_running(self):
        self.launch(status="completed")
        self.assertEqual(self.rows()["lane-2"]["state"], "idle")

    def test_branch_names_the_step(self):
        self.launch(prompt="in /home/x/Sources/dircachefs-lanes/lane-1 please")
        row = self.rows()["lane-1"]
        self.assertEqual(row["step"], "25.9b")
        self.assertEqual(row["state"], "running")

    def test_new_lane_path_names_the_lane(self):
        self.launch(prompt="in ~/Sources/dircachefs/lanes/lane-1 please")
        self.assertEqual(self.rows()["lane-1"]["state"], "running")

    def test_lane_in_prompt_recognises_both_paths(self):
        for prompt, lane in (
            ("~/Sources/dircachefs/lanes/lane-7", "7"),
            ("~/Sources/dircachefs-lanes/lane-8", "8"),
        ):
            self.assertEqual(
                dashboard_lanes.LANE_IN_PROMPT.search(prompt).group(1), lane)

    def test_agent_without_lane_is_recorded_but_not_shown(self):
        self.launch(prompt="no lane here")
        rows = self.rows()
        del rows["orchestrator"]
        self.assertEqual({r["state"] for r in rows.values()}, {"idle"})
        with open(os.path.join(self.dash, "running.json")) as f:
            self.assertIn("a1", json.load(f))

    def test_model_fallback_order(self):
        self.launch(model="opus")
        self.assertEqual(self.rows()["lane-2"]["model"], "opus")
        self.run_hook("subagent-stop", {"agent_id": "a1"})
        # resolvedModel beats the frontmatter.
        self.run_hook("post-agent", {
            "tool_input": {"prompt": "lane-2: dircachefs-lanes/lane-2",
                           "description": "d",
                           "subagent_type": "dcfs-implementer"},
            "tool_response": {"status": "async_launched", "agentId": "a2",
                              "resolvedModel": "claude-x"},
        })
        self.assertEqual(self.rows()["lane-2"]["model"], "claude-x")
        self.run_hook("subagent-stop", {"agent_id": "a2"})
        self.launch(agent_id="a3")
        self.assertEqual(self.rows()["lane-2"]["model"], "sonnet")

    def test_explicit_effort_wins_over_the_type_default(self):
        # dcfs-reviewer's frontmatter says high; the call passes medium.
        self.launch(subagent_type="dcfs-reviewer", effort="medium")
        self.assertEqual(self.rows()["lane-2"]["effort"], "medium")

    def test_unknown_agent_type_has_empty_model_and_effort(self):
        self.run_hook("post-agent", {
            "tool_input": {"prompt": "dircachefs-lanes/lane-2",
                           "description": "d", "subagent_type": "nosuch"},
            "tool_response": {"status": "async_launched", "agentId": "a1"},
        })
        row = self.rows()["lane-2"]
        self.assertEqual((row["model"], row["effort"]), ("", ""))


class AgyTest(Fixture):

    def test_agy_process_maps_to_its_lane(self):
        self.make_agy(42, "lane-1", ["--model", "gemini-x"])
        self.make_agy(43, "lane-2", ["--model=gemini-y"])
        self.launch(prompt="none")
        rows = self.rows()
        self.assertEqual(rows["lane-1"]["agent"], "agy")
        self.assertEqual(rows["lane-1"]["model"], "gemini-x")
        self.assertEqual(rows["lane-1"]["state"], "running")
        self.assertEqual(rows["lane-2"]["model"], "gemini-y")

    def test_effort_suffix_moves_to_the_effort_column(self):
        self.make_agy(42, "lane-1", ["--model", "gemini-3.8-flash-high"])
        self.make_agy(43, "lane-2", ["--model=gemini-4-argon-medium"])
        self.launch(prompt="none")
        rows = self.rows()
        self.assertEqual(
            (rows["lane-1"]["model"], rows["lane-1"]["effort"]),
            ("gemini-3.8-flash", "high"))
        self.assertEqual(
            (rows["lane-2"]["model"], rows["lane-2"]["effort"]),
            ("gemini-4-argon", "medium"))

    def test_model_without_effort_suffix_keeps_empty_effort(self):
        self.make_agy(42, "lane-1", ["--model", "gemini-x"])
        self.launch(prompt="none")
        self.assertEqual(self.rows()["lane-1"]["effort"], "")

    def test_agy_row_step_is_the_branch(self):
        self.make_agy(42, "lane-1", ["--model", "gemini-x"])
        self.make_agy(43, "lane-2", [])
        self.launch(prompt="none")
        self.assertEqual(self.rows()["lane-1"]["step"], "25.9b")
        self.assertEqual(self.rows()["lane-2"]["step"], "main")

    def test_agy_row_on_detached_head_has_no_step(self):
        self.write(os.path.join(self.lanes, "gitdir-1", "HEAD"), "abc123\n")
        self.make_agy(42, "lane-1", [])
        self.launch(prompt="none")
        self.assertEqual(self.rows()["lane-1"]["step"], "")

    def test_other_processes_and_missing_model(self):
        d = os.path.join(self.proc, "7")
        os.makedirs(d)
        self.write(os.path.join(d, "cmdline"), "bash\0")
        self.make_agy(8, "lane-1", [])
        os.makedirs(os.path.join(self.proc, "self"))  # not a process
        self.launch(prompt="none")
        self.assertEqual(self.rows()["lane-1"]["model"], "")
        self.assertEqual(self.rows()["lane-2"]["state"], "idle")

    def test_model_as_the_last_argument(self):
        self.make_agy(42, "lane-1", ["--model"])
        self.launch(prompt="none")
        self.assertEqual(self.rows()["lane-1"]["model"], "")

    def test_process_that_exited_mid_scan(self):
        os.makedirs(os.path.join(self.proc, "9", "cmdline"))  # unreadable
        self.launch(prompt="none")
        self.assertEqual(self.rows()["lane-1"]["state"], "idle")

    def test_agy_is_appended_to_the_agents_on_its_lane(self):
        self.make_agy(42, "lane-2", ["--model", "gemini-x-high"])
        self.launch()
        self.launch(agent_id="a2", subagent_type="dcfs-reviewer")
        row = self.rows()["lane-2"]
        self.assertEqual(row["agent"],
                         "dcfs-implementer, dcfs-reviewer, agy")
        self.assertEqual(row["model"], "sonnet, opus, gemini-x")
        self.assertEqual(row["effort"], "medium, high, high")
        self.assertEqual(row["step"], "main")

    def test_agy_stays_when_the_agent_on_its_lane_stops(self):
        self.make_agy(42, "lane-2", ["--model", "gemini-x"])
        self.launch()
        self.run_hook("subagent-stop", {"agent_id": "a1"})
        row = self.rows()["lane-2"]
        self.assertEqual(row["agent"], "agy")
        self.assertEqual(row["state"], "running")

    def test_agy_labels_with_mode_and_sandbox(self):
        self.make_agy(42, "lane-1", ["--mode", "plan"])
        self.make_agy(43, "lane-2", ["--sandbox"])
        self.launch(prompt="none")
        rows = self.rows()
        self.assertEqual(rows["lane-1"]["agent"], "agy, read-only")
        self.assertEqual(rows["lane-2"]["agent"], "agy, sandboxed")

    def test_agy_labels_with_both_mode_plan_and_sandbox(self):
        self.make_agy(42, "lane-1", ["--mode=plan", "--sandbox"])
        self.launch(prompt="none")
        self.assertEqual(self.rows()["lane-1"]["agent"],
                         "agy, read-only, sandboxed")


class BranchTest(Fixture):

    def test_non_step_branch_is_the_step(self):
        self.make_lane(3, "sweep-gemini")
        self.launch(prompt="dircachefs-lanes/lane-3")
        self.assertEqual(self.rows()["lane-3"]["step"], "sweep-gemini")

    def test_relative_gitdir_resolves_against_the_lane(self):
        self.write(os.path.join(self.lanes, "lane-1", ".git"),
                   "gitdir: ../gitdir-1\n")
        self.launch(prompt="dircachefs-lanes/lane-1")
        self.assertEqual(self.rows()["lane-1"]["step"], "25.9b")

    def test_detached_head_falls_back_to_the_description(self):
        self.write(os.path.join(self.lanes, "gitdir-1", "HEAD"), "abc123\n")
        self.launch(prompt="dircachefs-lanes/lane-1")
        self.assertEqual(self.rows()["lane-1"]["step"], "do thing")

    def test_unreadable_lane_gets_an_empty_row_not_a_failed_table(self):
        os.makedirs(os.path.join(self.lanes, "lane-3"))  # no .git
        self.launch(prompt="dircachefs-lanes/lane-3")
        self.assertEqual(self.rows()["lane-3"]["state"], "idle")
        self.assertEqual(self.rows()["lane-1"]["state"], "idle")


class PostMessageTest(Fixture):

    def message(self, to, **extra):
        return self.run_hook("post-message", {
            "tool_name": "SendMessage",
            "tool_input": dict({"to": to, "message": "go on"}, **extra),
        })

    def test_resumed_agent_runs_again(self):
        self.launch()
        self.run_hook("subagent-stop", {"agent_id": "a1"})
        self.assertEqual(self.rows()["lane-2"]["state"], "idle")
        out, err = self.message("a1")
        self.assertEqual((out, err), ("", ""))
        row = self.rows()["lane-2"]
        self.assertEqual(row["state"], "running")
        self.assertEqual(row["agent"], "dcfs-implementer")

    def test_resume_does_not_ask_for_an_upload(self):
        self.launch()
        self.run_hook("subagent-stop", {"agent_id": "a1"})
        out, _ = self.message("a1")
        self.assertEqual(out, "")

    def test_resumed_agent_stops_again(self):
        self.launch()
        self.run_hook("subagent-stop", {"agent_id": "a1"})
        self.message("a1")
        self.run_hook("subagent-stop", {"agent_id": "a1"})
        self.assertEqual(self.rows()["lane-2"]["state"], "idle")

    def test_unknown_or_running_target_prints_nothing(self):
        self.launch()
        self.assertEqual(self.message("nobody"), ("", ""))
        self.assertEqual(self.message("a1"), ("", ""))  # still running

    def test_stopped_target_prints_nothing(self):
        self.launch(prompt="no lane here")
        self.run_hook("subagent-stop", {"agent_id": "a1"})
        self.assertEqual(self.message("a1"), ("", ""))

    def test_subagent_originated_call_is_ignored(self):
        self.launch()
        self.run_hook("subagent-stop", {"agent_id": "a1"})
        out, err = self.run_hook("post-message", {
            "agent_id": "parent", "tool_input": {"to": "a1"}})
        self.assertEqual((out, err), ("", ""))
        self.assertEqual(self.rows()["lane-2"]["state"], "idle")

    def test_finished_is_capped_to_the_most_recent_50(self):
        for i in range(60):
            self.launch(agent_id="a%d" % i)
            self.run_hook("subagent-stop", {"agent_id": "a%d" % i})
        with open(os.path.join(self.dash, "finished.json")) as f:
            finished = json.load(f)
        self.assertEqual(len(finished), 50)
        self.assertNotIn("a9", finished)
        self.assertIn("a10", finished)
        self.assertIn("a59", finished)

    def test_message_without_target_prints_nothing(self):
        out, err = self.run_hook("post-message", {"tool_input": {}})
        self.assertEqual((out, err), ("", ""))

    def test_malformed_message_event(self):
        out, err = self.run_hook("post-message", {})
        self.assertEqual(out, "")
        self.assertEqual(len(err.splitlines()), 1)


class WriteAtomicTest(unittest.TestCase):

    def test_failed_write_leaves_no_temp_file(self):
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(TypeError):
                dashboard_lanes.write_atomic(os.path.join(d, "f"), 123)
            self.assertEqual(os.listdir(d), [])


class StopTest(Fixture):

    def stop(self, **kw):
        payload = {"stop_hook_active": False}
        payload.update(kw)
        return self.run_hook("stop", payload)

    def test_stop_prints_nothing_for_a_changed_table(self):
        # Regression guard: a changed lanes table is not announced at Stop.
        self.launch()
        self.assertEqual(self.stop(), ("", ""))

    def test_never_blocks_when_stop_hook_active(self):
        self.assertEqual(self.stop(stop_hook_active=True)[0], "")

    def test_subagent_stop_is_ignored(self):
        self.assertEqual(self.stop(agent_id="a1")[0], "")
        self.assertFalse(os.path.exists(os.path.join(self.dash, "lanes.json")))

    def test_show_prints_the_file(self):
        self.stop()
        out, _ = self.run_hook("show", {})
        with open(os.path.join(self.dash, "lanes.json")) as f:
            self.assertEqual(out, f.read())


class MalformedTest(Fixture):

    def check(self, sub, text):
        out, err = self.run_hook(sub, text)
        self.assertEqual(out, "")
        self.assertEqual(len(err.splitlines()), 1)

    def test_not_json(self):
        self.check("post-agent", "{nope")

    def test_not_an_object(self):
        self.check("stop", "[1]")

    def test_missing_fields(self):
        self.check("post-agent", {"tool_input": {}})
        self.check("subagent-stop", {})

    def test_unknown_agent_stop_is_not_an_error_and_regenerates(self):
        out, err = self.run_hook("subagent-stop", {"agent_id": "never"})
        self.assertEqual((out, err), ("", ""))
        self.assertIn("lane-1", self.rows())

    def test_state_file_of_the_wrong_type(self):
        os.makedirs(self.dash)
        self.write(os.path.join(self.dash, "running.json"), "[]")
        self.check("subagent-stop", {"agent_id": "a1"})

    def test_state_file_that_is_not_json(self):
        os.makedirs(self.dash)
        self.write(os.path.join(self.dash, "running.json"), "{nope")
        self.check("subagent-stop", {"agent_id": "a1"})

    def test_empty_stdin_is_an_empty_event(self):
        self.check("subagent-stop", "")

    def test_show_before_any_file(self):
        self.check("show", "")

    def test_show_does_not_read_stdin(self):
        class Tty:
            def read(self):
                raise AssertionError("show read stdin")

        self.run_hook("stop", {"stop_hook_active": False})
        out = io.StringIO()
        dashboard_lanes.main(["show"], stdin=Tty(), stdout=out,
                             stderr=io.StringIO(), env=self.env)
        self.assertIn("orchestrator", out.getvalue())

    def test_no_arguments(self):
        out, err = io.StringIO(), io.StringIO()
        code = dashboard_lanes.main(
            [], stdin=io.StringIO(""), stdout=out, stderr=err, env=self.env)
        self.assertEqual((code, out.getvalue()), (0, ""))
        self.assertEqual(len(err.getvalue().splitlines()), 1)

    def test_lock_file_is_taken_in_the_dashboard_dir(self):
        self.run_hook("stop", {})
        self.assertTrue(os.path.exists(os.path.join(self.dash, "lock")))

    def test_unknown_subcommand(self):
        out, err = io.StringIO(), io.StringIO()
        code = dashboard_lanes.main(
            ["bogus"], stdin=io.StringIO("{}"), stdout=out, stderr=err,
            env=self.env)
        self.assertEqual((code, out.getvalue()), (0, ""))
        self.assertEqual(len(err.getvalue().splitlines()), 1)

    def test_mark_uploaded_is_an_unknown_subcommand(self):
        # With lanes.json present, mark-uploaded used to succeed silently;
        # now it is an unknown subcommand like any other.
        self.run_hook("stop", {"stop_hook_active": False})
        out, err = io.StringIO(), io.StringIO()
        code = dashboard_lanes.main(
            ["mark-uploaded", "lanes"], stdin=io.StringIO(""), stdout=out,
            stderr=err, env=self.env)
        self.assertEqual((code, out.getvalue()), (0, ""))
        self.assertEqual(len(err.getvalue().splitlines()), 1)


class EnvFromEnvironTest(unittest.TestCase):

    def test_dashboard_dir_from_environment(self):
        env = dashboard_lanes.Env.from_environ({"DCFS_DASHBOARD_DIR": "/x"})
        self.assertEqual(env.dashboard_dir, "/x")

    def test_default_dashboard_dir(self):
        env = dashboard_lanes.Env.from_environ({"HOME": "/h"})
        self.assertEqual(env.dashboard_dir, "/h/.cache/dcfs-dashboard")
        self.assertEqual(env.lanes_root, "/h/Sources/dircachefs/lanes")

    def test_main_repo_from_environment(self):
        env = dashboard_lanes.Env.from_environ({"DCFS_MAIN_REPO": "/repo"})
        self.assertEqual(env.main_repo, "/repo")

    def test_the_ledger_is_in_the_dashboard_dir_not_the_repo(self):
        env = dashboard_lanes.Env.from_environ(
            {"DCFS_DASHBOARD_DIR": "/x", "DCFS_MAIN_REPO": "/repo"})
        self.assertEqual(env.ledger_path(), "/x/dispatch_ledger.tsv")

    def test_the_default_ledger_is_beside_the_other_telemetry(self):
        env = dashboard_lanes.Env.from_environ({"HOME": "/h"})
        self.assertEqual(env.ledger_path(),
                         "/h/.cache/dcfs-dashboard/dispatch_ledger.tsv")


class CountingRulesTest(unittest.TestCase):

    def count(self, text, lang):
        return dashboard_lanes.count_sloc(text.splitlines(), lang)

    def test_cpp_counting(self):
        src = (
            "// comment only\n"
            "\n"
            "/* block comment\n"
            "   still block\n"
            "*/\n"
            "int a = 1;\n"
            "int b = 2; // inline comment\n"
            "/* single line block */\n"
            "int c = 3; /* inline block */\n"
        )
        self.assertEqual(self.count(src, "C++"), 3)

    def test_c_counting(self):
        src = (
            "/* header block */\n"
            "#include <stdio.h>\n"
            "// line comment\n"
            "int main(void) {\n"
            "    return 0;\n"
            "}\n"
        )
        self.assertEqual(self.count(src, "C"), 4)

    def test_clang_query_counting(self):
        src = (
            "// A matcher\n"
            "match varDecl().bind(\"v\")\n"
            "/* block comment */\n"
        )
        self.assertEqual(self.count(src, "clang-query"), 1)

    def test_tla_counting(self):
        src = (
            "\\* Line comment\n"
            "(* Boxed comment\n"
            "   more comment *)\n"
            "---------------- MODULE test ----------------\n"
            "EXTENDS Naturals\n"
            "VARIABLE x\n"
            "Init == x = 0\n"
            "=============================================\n"
        )
        self.assertEqual(self.count(src, "TLA+"), 5)

    def test_shell_counting(self):
        src = (
            "#!/bin/bash\n"
            "# Comment line\n"
            "\n"
            "set -euo pipefail\n"
            "echo 'hello' # inline comment\n"
        )
        self.assertEqual(self.count(src, "shell"), 2)

    def test_python_counting(self):
        src = (
            "# License header\n"
            "import os\n"
            "\n"
            "# Function doc\n"
            "def foo():\n"
            "    return 1\n"
        )
        self.assertEqual(self.count(src, "Python"), 3)

    def test_starlark_counting(self):
        src = (
            "# BUILD file\n"
            "load(\":r.bzl\", \"r\")\n"
            "\n"
            "r(name = \"x\")\n"
        )
        self.assertEqual(self.count(src, "Starlark"), 2)


class AreaRulesTest(unittest.TestCase):

    def classify(self, path):
        return dashboard_lanes.classify_file(path)

    def test_prod_area(self):
        self.assertEqual(self.classify("dcfs/main.cc"), ("prod", "C++"))
        self.assertEqual(self.classify("dcfs/backing.h"), ("prod", "C++"))
        self.assertEqual(
            self.classify("dcfs/BUILD.bazel"), ("prod", "Starlark")
        )

    def test_test_area(self):
        self.assertEqual(
            self.classify("dcfs/testonly/fake.cc"), ("test", "C++")
        )
        self.assertEqual(self.classify("dcfs/backing_test.cc"), ("test", "C++"))
        self.assertEqual(
            self.classify("dcfs/test_helper_test.h"), ("test", "C++")
        )
        self.assertEqual(
            self.classify("dcfs/script_test.py"), ("test", "Python")
        )
        self.assertEqual(self.classify("dcfs/guest_test.sh"), ("test", "shell"))
        self.assertEqual(
            self.classify("test/qemu/guest/init"), ("test", "shell")
        )
        self.assertEqual(self.classify("test/qemu/run.sh"), ("test", "shell"))
        self.assertEqual(
            self.classify("test/qemu/BUILD.bazel"), ("test", "Starlark")
        )

    def test_model_area(self):
        self.assertEqual(self.classify("formal/dcfs.tla"), ("model", "TLA+"))
        self.assertEqual(
            self.classify("formal/BUILD.bazel"), ("model", "Starlark")
        )

    def test_tools_area(self):
        self.assertEqual(
            self.classify("tools/agents/dashboard_lanes.py"),
            ("tools", "Python"),
        )
        self.assertEqual(self.classify("bench/bench.cc"), ("tools", "C++"))
        self.assertEqual(
            self.classify("tools/style_matchers/rule.query"),
            ("tools", "clang-query"),
        )
        self.assertEqual(self.classify("tools/testutil.c"), ("tools", "C"))

    def test_skipped_files(self):
        self.assertEqual(self.classify("README.md"), ("tools", None))
        self.assertEqual(self.classify("dcfs/doc.txt"), ("prod", None))
        self.assertEqual(self.classify("MODULE.bazel.lock"), ("tools", None))


class HeadChangeTriggerTest(Fixture):

    def test_sloc_regenerated_when_head_changes(self):
        self.commit_file("dcfs/foo.cc", "int x = 1;\n")
        self.run_hook("stop", {"stop_hook_active": False})
        rows1 = self.sloc_rows()
        prod_row1 = next(
            r for r in rows1 if r["area"] == "prod" and r["language"] == "C++"
        )
        self.assertEqual(prod_row1["sloc"], 1)

        # Stop again without commits: does not regenerate, sloc unchanged.
        self.run_hook("stop", {"stop_hook_active": False})
        self.assertEqual(self.sloc_rows(), rows1)

        # Add commit changing main HEAD: stop regenerates with new count.
        self.commit_file("dcfs/foo.cc", "int x = 1;\nint y = 2;\n")
        self.run_hook("stop", {"stop_hook_active": False})
        rows2 = self.sloc_rows()
        prod_row2 = next(
            r for r in rows2 if r["area"] == "prod" and r["language"] == "C++"
        )
        self.assertEqual(prod_row2["sloc"], 2)

    def test_sloc_rows_order_and_format(self):
        self.commit_file("dcfs/a.cc", "int a = 1;\nint b = 2;\n")
        self.commit_file("dcfs/BUILD.bazel", "# comment\ncall()\n")
        self.commit_file("test/t.sh", "echo 1\necho 2\necho 3\n")
        self.commit_file("formal/m.tla", "Init == TRUE\n")
        self.commit_file("tools/s.py", "x = 1\n")
        self.run_hook("stop", {"stop_hook_active": False})
        rows = self.sloc_rows()
        for r in rows:
            self.assertEqual(set(r.keys()), {"area", "language", "sloc"})

        # The last 4 rows must be the 'all' rows in order.
        all_rows = rows[-4:]
        self.assertEqual(
            [r["area"] for r in all_rows],
            ["prod", "test", "model", "tools"],
        )
        self.assertEqual({r["language"] for r in all_rows}, {"all"})

        # Detail rows grouped by area in order: prod, test, model, tools.
        detail_rows = rows[:-4]
        seen_areas = []
        for r in detail_rows:
            if not seen_areas or seen_areas[-1] != r["area"]:
                seen_areas.append(r["area"])
        self.assertEqual(seen_areas, ["prod", "test", "model", "tools"])

        # In prod, C++ (2) comes before Starlark (1).
        prod_langs = [
            r["language"] for r in detail_rows if r["area"] == "prod"
        ]
        self.assertEqual(prod_langs, ["C++", "Starlark"])


class DispatchLedgerTest(Fixture):

    def setUp(self):
        super().setUp()
        self.env.now = lambda: "2026-10-17T15:00:00Z"
        self.write(os.path.join(self.agents, "dcfs-mechanical.md"),
                   "---\nname: dcfs-mechanical\nmodel: haiku\neffort: low\n"
                   "---\nbody\n")
        self.write(os.path.join(self.agents, "dcfs-investigator.md"),
                   "---\nname: dcfs-investigator\nmodel: sonnet\neffort: high\n"
                   "---\nbody\n")
        self.write(os.path.join(self.agents, "dcfs-protocol.md"),
                   "---\nname: dcfs-protocol\nmodel: opus\neffort: high\n"
                   "---\nbody\n")
        self.write(os.path.join(self.agents, "dcfs-style-reviewer.md"),
                   "---\nname: dcfs-style-reviewer\nmodel: sonnet\n"
                   "effort: medium\n---\nbody\n")

    def ledger_rows(self):
        path = os.path.join(self.dash, "dispatch_ledger.tsv")
        if not os.path.exists(path):
            return []
        with open(path, encoding="utf-8") as f:
            lines = f.read().splitlines()
        if not lines:
            return []
        header = lines[0].split("\t")
        rows = []
        for line in lines[1:]:
            if line.strip():
                rows.append(dict(zip(header, line.split("\t"))))
        return rows

    def run_cmd(self, argv):
        out, err = io.StringIO(), io.StringIO()
        code = dashboard_lanes.main(
            argv, stdin=io.StringIO(""), stdout=out, stderr=err,
            env=self.env)
        self.assertEqual(code, 0)
        return out.getvalue(), err.getvalue()

    def test_post_agent_records_dispatch_in_ledger(self):
        self.launch(agent_id="a1", prompt="dircachefs-lanes/lane-1")
        rows = self.ledger_rows()
        self.assertEqual(len(rows), 1)
        r = rows[0]
        self.assertEqual(r["id"], "a1")
        self.assertEqual(r["dispatched"], "2026-10-17T15:00:00Z")
        self.assertEqual(r["step"], "25.9b")
        self.assertEqual(r["task_class"], "implementation")
        self.assertEqual(r["agent"], "dcfs-implementer")
        self.assertEqual(r["model"], "sonnet")
        self.assertEqual(r["effort"], "medium")
        self.assertEqual(r["tokens"], "")
        self.assertEqual(r["duration_s"], "")
        self.assertEqual(r["verdict"], "")

    def test_task_class_mapping_for_all_types(self):
        mappings = [
            ("dcfs-mechanical", "mechanical"),
            ("dcfs-implementer", "implementation"),
            ("dcfs-investigator", "investigation"),
            ("dcfs-protocol", "protocol"),
            ("dcfs-reviewer", "review"),
            ("dcfs-style-reviewer", "style-review"),
        ]
        for i, (agent_type, expected_class) in enumerate(mappings):
            self.launch(agent_id=f"a_{i}", subagent_type=agent_type,
                        prompt="lane-2: dircachefs-lanes/lane-2")
        rows = self.ledger_rows()
        self.assertEqual(len(rows), len(mappings))
        for row, (_, expected_class) in zip(rows, mappings):
            self.assertEqual(row["task_class"], expected_class)

    def test_generated_id_when_not_provided(self):
        self.run_hook("post-agent", {
            "tool_input": {
                "prompt": "dircachefs-lanes/lane-1",
                "description": "standalone task",
                "subagent_type": "dcfs-implementer",
            },
            "tool_response": {"status": "completed"},
        })
        rows = self.ledger_rows()
        self.assertEqual(len(rows), 1)
        self.assertTrue(len(rows[0]["id"]) > 0)
        self.assertEqual(rows[0]["step"], "25.9b")

    def test_subagent_stop_fills_tokens_and_duration(self):
        self.launch(agent_id="a1")
        self.run_hook("subagent-stop", {
            "agent_id": "a1",
            "tokens": 12500,
            "duration_s": 42.5,
        })
        rows = self.ledger_rows()
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["tokens"], "12500")
        self.assertEqual(rows[0]["duration_s"], "42.5")

    def test_subagent_stop_without_metrics_leaves_blank(self):
        self.launch(agent_id="a1")
        self.run_hook("subagent-stop", {"agent_id": "a1"})
        rows = self.ledger_rows()
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["tokens"], "")
        self.assertEqual(rows[0]["duration_s"], "")

    def test_subagent_stop_unknown_agent_does_not_fail(self):
        out, err = self.run_hook("subagent-stop", {
            "agent_id": "unknown_stop",
            "tokens": 500,
        })
        self.assertEqual((out, err), ("", ""))

    def stop_payload(self, transcript):
        with open(os.path.join(TESTDATA, "subagent_stop.json"),
                  encoding="utf-8") as f:
            payload = json.load(f)
        payload["agent_transcript_path"] = transcript
        return payload

    def test_subagent_stop_sums_transcript_usage(self):
        self.launch(agent_id="a1")
        out, err = self.run_hook("subagent-stop", self.stop_payload(
            os.path.join(TESTDATA, "agent-a1.jsonl")))
        self.assertEqual((out, err), ("", ""))
        (r,) = self.ledger_rows()
        # msg_1 is written twice and counts once, by its last usage block.
        self.assertEqual(r["input_tokens"], "5")
        self.assertEqual(r["output_tokens"], "57")
        self.assertEqual(r["cache_read_tokens"], "1000")
        self.assertEqual(r["cache_creation_tokens"], "1200")
        self.assertEqual(r["tokens"], str(5 + 57 + 1000 + 1200))
        self.assertEqual(r["duration_s"], "75")

    def test_payload_metrics_win_over_transcript(self):
        self.launch(agent_id="a1")
        payload = self.stop_payload(os.path.join(TESTDATA, "agent-a1.jsonl"))
        payload.update(tokens=7, duration_s=3)
        self.run_hook("subagent-stop", payload)
        (r,) = self.ledger_rows()
        self.assertEqual((r["tokens"], r["duration_s"]), ("7", "3"))
        self.assertEqual(r["output_tokens"], "57")

    def assert_transcript_failure(self, transcript, reason):
        self.launch(agent_id="a1")
        out, err = self.run_hook("subagent-stop",
                                 self.stop_payload(transcript))
        self.assertEqual(out, "")
        self.assertIn("ledger", err)
        self.assertIn(reason, err)
        (r,) = self.ledger_rows()
        self.assertEqual((r["tokens"], r["duration_s"]), ("", ""))
        self.assertEqual(r["output_tokens"], "")

    def test_missing_transcript_is_reported(self):
        self.assert_transcript_failure(
            os.path.join(self.dash, "nope.jsonl"), "unreadable")

    def test_malformed_transcript_line_is_reported(self):
        path = os.path.join(self.dash, "bad.jsonl")
        os.makedirs(self.dash)
        self.write(path, '{"timestamp":"2026-10-18T10:00:00Z"}\n{oops\n')
        self.assert_transcript_failure(path, "line 2 is not JSON")

    def test_non_object_transcript_line_is_reported(self):
        path = os.path.join(self.dash, "bad.jsonl")
        os.makedirs(self.dash)
        self.write(path, "[1]\n")
        self.assert_transcript_failure(path, "line 1 is not an object")

    def test_transcript_without_usage_is_reported(self):
        path = os.path.join(self.dash, "empty.jsonl")
        os.makedirs(self.dash)
        self.write(path, '{"type":"user","message":{"content":"hi"}}\n\n'
                         '{"message":{"usage":3}}\n')
        self.assert_transcript_failure(path, "no usage blocks")

    def add_transcript(self, agent_id, lines):
        d = os.path.join(self.env.projects_dir, "proj", "sess", "subagents")
        os.makedirs(d, exist_ok=True)
        self.write(os.path.join(d, "agent-%s.jsonl" % agent_id), lines)

    def test_backfill_tokens_fills_empty_rows_only(self):
        self.launch(agent_id="a1")
        self.launch(agent_id="gone")
        self.launch(agent_id="bad")
        self.launch(agent_id="done")
        self.run_cmd(["ledger", "set", "done", "tokens=99"])
        with open(os.path.join(TESTDATA, "agent-a1.jsonl"),
                  encoding="utf-8") as f:
            self.add_transcript("a1", f.read())
        self.add_transcript("done", "ignored\n")
        self.add_transcript("bad", "{oops\n")
        out, err = self.run_cmd(["ledger", "backfill-tokens"])
        self.assertEqual(out, "filled 1, no transcript 1, failed 1\n")
        self.assertIn("line 1 is not JSON", err)
        rows = {r["id"]: r for r in self.ledger_rows()}
        self.assertEqual(rows["a1"]["tokens"], "2262")
        self.assertEqual(rows["a1"]["duration_s"], "75")
        self.assertEqual(rows["gone"]["tokens"], "")
        self.assertEqual(rows["bad"]["tokens"], "")
        self.assertEqual(rows["done"]["tokens"], "99")

    def test_backfill_tokens_takes_no_arguments(self):
        with self.assertRaises(ValueError):
            dashboard_lanes.ledger(self.env, ["backfill-tokens", "x"])

    def add_subagent(self, agent_id, transcript=None, meta=None):
        """Installs fixture transcript and meta.json files for agent_id."""
        self.add_transcript(agent_id, read_fixture(
            transcript or "agent-a1.jsonl"))
        d = os.path.join(self.env.projects_dir, "proj", "sess", "subagents")
        self.write(os.path.join(d, "agent-%s.meta.json" % agent_id),
                   read_fixture(meta or "agent-a1.meta.json"))

    def test_restore_missing_adds_rows_only_for_absent_agents(self):
        self.launch(agent_id="present")
        self.add_subagent("present")
        self.add_subagent("a1")
        out, err = self.run_cmd(["ledger", "restore-missing"])
        self.assertEqual(out, "restored 1\n")
        self.assertEqual(err, "")
        rows = {r["id"]: r for r in self.ledger_rows()}
        self.assertEqual(set(rows), {"present", "a1"})
        self.assertEqual(rows["present"]["tokens"], "")
        r = rows["a1"]
        self.assertEqual(
            (r["dispatched"], r["step"], r["agent"], r["model"],
             r["task_class"], r["tokens"], r["duration_s"],
             r["output_tokens"]),
            ("2026-10-18T10:00:00Z", "26.1: restore me",
             "dcfs-implementer", "claude-sonnet-5-5", "implementation",
             "2262", "75", "57"))

    def test_restore_missing_second_run_adds_nothing(self):
        self.add_subagent("a1")
        self.run_cmd(["ledger", "restore-missing"])
        before = read_fixture(self.env.ledger_path())
        out, _ = self.run_cmd(["ledger", "restore-missing"])
        self.assertEqual(out, "restored 0\n")
        self.assertEqual(read_fixture(self.env.ledger_path()), before)

    def test_restore_missing_since_skips_earlier_agents(self):
        self.add_subagent("a1")
        out, _ = self.run_cmd(
            ["ledger", "restore-missing", "--since", "2026-10-18T10:00:01Z"])
        self.assertEqual(out, "restored 0\n")
        self.assertEqual(self.ledger_rows(), [])

    def test_restore_missing_reports_bad_transcript(self):
        self.add_subagent("a1")
        self.add_subagent("bad", transcript="bad.jsonl")
        out, err = self.run_cmd(["ledger", "restore-missing"])
        self.assertEqual(out, "restored 1\n")
        self.assertIn("line 1 is not JSON", err)
        self.assertEqual([r["id"] for r in self.ledger_rows()], ["a1"])

    def test_restore_missing_rejects_unknown_arguments(self):
        with self.assertRaises(ValueError):
            dashboard_lanes.ledger(self.env, ["restore-missing", "x"])

    def test_foreground_completion_with_tokens_and_duration(self):
        self.run_hook("post-agent", {
            "tool_input": {
                "prompt": "dircachefs-lanes/lane-1",
                "description": "quick fix",
                "subagent_type": "dcfs-mechanical",
            },
            "tool_response": {
                "status": "completed",
                "agentId": "fg-1",
                "tokens": 300,
                "duration_s": 4.2,
            },
        })
        rows = self.ledger_rows()
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["id"], "fg-1")
        self.assertEqual(rows[0]["tokens"], "300")
        self.assertEqual(rows[0]["duration_s"], "4.2")

    def test_failure_to_write_ledger_never_fails_hook(self):
        not_a_dir = os.path.join(self.proc, "not_a_dir")
        self.write(not_a_dir, "file")
        self.env.ledger_path = lambda: os.path.join(
            not_a_dir, "dispatch_ledger.tsv")
        out, err = self.launch(agent_id="a1")
        self.assertEqual(out, "")
        self.assertLessEqual(len(err.splitlines()), 1)
        self.assertIn("ledger", err)

    def test_ledger_add_command_for_orchestrator(self):
        out, err = self.run_cmd([
            "ledger", "add",
            "step=26.31",
            "task_class=investigation",
            "agent=agy",
            "model=gemini-3.8-flash-high",
            "notes=quota delta 43 pts",
        ])
        self.assertEqual((out, err), ("", ""))
        rows = self.ledger_rows()
        self.assertEqual(len(rows), 1)
        r = rows[0]
        self.assertEqual(r["step"], "26.31")
        self.assertEqual(r["task_class"], "investigation")
        self.assertEqual(r["agent"], "agy")
        self.assertEqual(r["model"], "gemini-3.8-flash")
        self.assertEqual(r["effort"], "high")
        self.assertEqual(r["tokens"], "")
        self.assertEqual(r["notes"], "quota delta 43 pts")
        self.assertEqual(r["dispatched"], "2026-10-17T15:00:00Z")
        self.assertTrue(len(r["id"]) > 0)

    def test_ledger_add_records_usage_columns(self):
        self.run_cmd([
            "ledger", "add",
            "step=25.49d",
            "agent=agy",
            "tokens=3300",
            "input_tokens=3000",
            "output_tokens=300",
            "cache_read_tokens=14000",
            "cache_creation_tokens=7",
        ])
        r = self.ledger_rows()[0]
        self.assertEqual(r["tokens"], "3300")
        self.assertEqual(r["input_tokens"], "3000")
        self.assertEqual(r["output_tokens"], "300")
        self.assertEqual(r["cache_read_tokens"], "14000")
        self.assertEqual(r["cache_creation_tokens"], "7")

    def test_ledger_add_with_explicit_id(self):
        self.run_cmd([
            "ledger", "add", "job-42",
            "step=12.23",
            "model=gemini-4-argon-medium",
        ])
        rows = self.ledger_rows()
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["id"], "job-42")
        self.assertEqual(rows[0]["model"], "gemini-4-argon")
        self.assertEqual(rows[0]["effort"], "medium")

    def test_ledger_set_outcome_fields(self):
        self.run_cmd([
            "ledger", "add", "job-100",
            "step=25.10",
            "task_class=implementation",
            "agent=dcfs-implementer",
            "model=sonnet",
            "effort=medium",
        ])
        out, err = self.run_cmd([
            "ledger", "set", "job-100",
            "rounds=2",
            "blockers=0",
            "shoulds=1",
            "nits=3",
            "escapes=0",
            "verdict=accepted",
            "notes=clean merge",
        ])
        self.assertEqual((out, err), ("", ""))
        rows = self.ledger_rows()
        self.assertEqual(len(rows), 1)
        r = rows[0]
        self.assertEqual(r["id"], "job-100")
        self.assertEqual(r["rounds"], "2")
        self.assertEqual(r["blockers"], "0")
        self.assertEqual(r["shoulds"], "1")
        self.assertEqual(r["nits"], "3")
        self.assertEqual(r["escapes"], "0")
        self.assertEqual(r["verdict"], "accepted")
        self.assertEqual(r["notes"], "clean merge")

    def test_ledger_set_unknown_id_fails_cleanly(self):
        out, err = self.run_cmd(["ledger", "set", "no-such-id", "rounds=1"])
        self.assertEqual(out, "")
        self.assertEqual(len(err.splitlines()), 1)
        self.assertIn("no-such-id", err)

    def test_ledger_set_overrides_task_class(self):
        self.run_cmd(["ledger", "add", "job-200", "task_class=mechanical"])
        self.run_cmd(["ledger", "set", "job-200", "task_class=protocol"])
        rows = self.ledger_rows()
        self.assertEqual(rows[0]["task_class"], "protocol")

    def test_ledger_by_parent_sums_own_and_delegated_tokens(self):
        self.run_cmd(["ledger", "add", "step=25.49", "agent=dcfs-implementer",
                      "tokens=1000"])
        self.run_cmd(["ledger", "add", "step=25.49", "agent=dcfs-implementer",
                      "tokens=500"])
        self.run_cmd(["ledger", "add", "step=25.97", "agent=agy",
                      "tokens=300", "notes=foreman mode=single; parent=25.49; "
                      "worker=300"])
        self.run_cmd(["ledger", "add", "step=25.98", "agent=agy",
                      "tokens=200", "notes=foreman mode=single; parent=25.49"])
        self.run_cmd(["ledger", "add", "step=26.1", "agent=dcfs-mechanical",
                      "tokens=400"])
        out, err = self.run_cmd(["ledger", "by-parent"])
        self.assertEqual(err, "")
        self.assertEqual(out.splitlines(), [
            "step\town_tokens\tdelegated_tokens\tdelegated_rows"
            "\tdelegated_pct",
            "25.49\t1500\t500\t2\t25.0",
            "26.1\t400\t0\t0\t0.0",
        ])

    def test_ledger_parent_reads_the_token_only_at_a_boundary(self):
        self.assertEqual(
            dashboard_lanes.ledger_parent(
                {"notes": "foreman mode=orchestrator; parent=25.49; w=1"}),
            "25.49")
        self.assertEqual(dashboard_lanes.ledger_parent({"notes": "a; b"}), "")
        self.assertEqual(
            dashboard_lanes.ledger_parent({"notes": "noparent=3"}), "")

    def test_ledger_by_parent_delegated_only_step(self):
        self.run_cmd(["ledger", "add", "step=a", "tokens=50",
                      "notes=foreman mode=single; parent=7.7"])
        out, _ = self.run_cmd(["ledger", "by-parent"])
        self.assertEqual(out.splitlines()[1:], ["7.7\t0\t50\t1\t100.0"])

    def test_ledger_by_parent_step_argument_filters(self):
        self.run_cmd(["ledger", "add", "step=1.1", "tokens=5"])
        self.run_cmd(["ledger", "add", "step=2.2", "tokens=6"])
        out, _ = self.run_cmd(["ledger", "by-parent", "2.2"])
        self.assertEqual(out.splitlines()[1:], ["2.2\t6\t0\t0\t0.0"])

    def test_ledger_by_parent_rejects_two_arguments(self):
        out, err = io.StringIO(), io.StringIO()
        # main reports failures on stderr and always returns 0 (its docstring).
        code = dashboard_lanes.main(
            ["ledger", "by-parent", "a", "b"],
            stdin=io.StringIO(""), stdout=out, stderr=err, env=self.env)
        self.assertEqual(code, 0)
        self.assertEqual(out.getvalue(), "")
        self.assertIn("usage: ledger by-parent [STEP]", err.getvalue())

    def test_ledger_by_parent_empty_tokens_count_zero(self):
        self.run_cmd(["ledger", "add", "step=3.3"])
        out, _ = self.run_cmd(["ledger", "by-parent"])
        self.assertEqual(out.splitlines()[1:], ["3.3\t0\t0\t0\t0.0"])

    def test_ledger_by_parent_one_step_lists_it_even_without_rows(self):
        self.run_cmd(["ledger", "add", "step=1.1", "tokens=5"])
        out, _ = self.run_cmd(["ledger", "by-parent", "9.9"])
        self.assertEqual(out.splitlines()[1:], ["9.9\t0\t0\t0\t0.0"])

    def test_ledger_unknown_subcommand(self):
        out, err = self.run_cmd(["ledger", "bogus"])
        self.assertEqual(out, "")
        self.assertEqual(len(err.splitlines()), 1)


CLAUDE_USAGE_FIXTURE = (
    "Currentsession\n"
    "▌ 1%used\n"
    "Resets10:40pm(America/Los_Angeles)\n"
    "Currentweek(allmodels)\n"
    "████████████████████████████▍ 57%used\n"
    "ResetsOct23,1am(America/Los_Angeles)\n"
)

# The panel read at 2026-11-20T08:01:01Z, a minute after the week reset at
# 00:00 PST: it still shows the week that ended (journalctl
# dcfs-dashboard-refresh, 2026-11-20; docs/plan/notes/f1149-stale-panel.md).
STALE_WEEK_PANEL = (
    "Current week (all models)\n"
    "\u2588\u2588\u2588\u2588\u258c 91% used\n"
    "Resets Nov 20, 12am (America/Los_Angeles)\n"
)

# The panel of the week that followed it.
NEW_WEEK_PANEL = (
    "Current week (all models)\n"
    "\u258c 1% used\n"
    "Resets Nov 27, 12am (America/Los_Angeles)\n"
)

AGY_USAGE_FIXTURE = (
    "Gemini Models\tWeekly Limit Remaining\t42%\t2026-10-24T03:07:32Z\n"
    "Gemini Models\tFive Hour Limit Remaining\t56%\t2026-10-18T03:38:16Z\n"
    "Claude and GPT models\tWeekly Limit Remaining\t44%\t"
    "2026-10-24T19:55:29Z\n"
    "Claude and GPT models\tFive Hour Limit Remaining\t0%\t"
    "2026-10-18T02:20:58Z\n"
    "Gemini 4 Argon\tGemini 4 Argon Weekly Limit\t28%\t2026-10-24T03:46:13Z\n"
)

CODEX_USAGE_FIXTURE = json.dumps({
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

GO_USAGE_FIXTURE = (
    "five-hour  12.3% used  resets 2026-10-17T20:00:00Z\n"
    "week       45.6% used  resets 2026-10-24T15:00:00Z\n"
    "month      78.9% used  resets 2026-11-01T00:00:00Z\n"
)

CLOUDFLARE_USAGE_FIXTURE = "daily  25.0% used  resets 2026-11-03T00:00:00Z\n"
CONSOLE_CMD = ["python3", "-I", "tools/agents/console_balance.py", "read",
               "--record"]

OLLAMA_USAGE_FIXTURE = "month  25.0% used  resets 2026-12-04T17:17:55Z\n"

CONSOLE_USAGE_FIXTURE = (
    "month  12.5% used  resets 2026-12-10T00:00:00Z\n"
    "promotional $175.00 left of $200.00; purchased $15.37 (recorded, never "
    "spent toward); source Console prepaid/credits, read "
    "2026-11-08T04:28:27Z\n"
    "window 2026-11-07T01:46:14Z to 2026-12-10T00:00:00Z; recorded\n")


class UsageParsersTest(unittest.TestCase):

    def test_parse_claude_usage(self):
        env = dashboard_lanes.Env.from_environ({"HOME": "/tmp"})
        env.now = lambda: "2026-10-17T15:00:00Z"
        rows = dashboard_lanes.parse_claude_usage(CLAUDE_USAGE_FIXTURE, env)
        expected = [
            {
                "pool": "Claude session",
                "used_pct": 1,
                "resets": "2026-10-18T05:40:00Z",
            },
            {
                "pool": "Claude week",
                "used_pct": 57,
                "resets": "2026-10-23T08:00:00Z",
            },
        ]
        self.assertEqual(rows, expected)

    def test_parse_agy_usage(self):
        rows = dashboard_lanes.parse_agy_usage(AGY_USAGE_FIXTURE)
        expected = [
            {
                "pool": "Gemini week",
                "used_pct": 58,
                "resets": "2026-10-24T03:07:32Z",
            },
            {
                "pool": "Gemini five-hour",
                "used_pct": 44,
                "resets": "2026-10-18T03:38:16Z",
            },
            {
                "pool": "agy Claude/GPT week",
                "used_pct": 56,
                "resets": "2026-10-24T19:55:29Z",
            },
            {
                "pool": "agy Claude/GPT five-hour",
                "used_pct": 100,
                "resets": "2026-10-18T02:20:58Z",
            },
        ]
        self.assertEqual(rows, expected)

    def test_the_retired_argon_pool_has_no_code_symbol(self):
        self.assertFalse(hasattr(dashboard_lanes, "ARGON_WEEK"))

    def test_an_argon_only_panel_is_not_a_gemini_reading(self):
        text = "Gemini 4 Argon\tWeekly\t28%\t2026-10-24T03:46:13Z\n"
        self.assertEqual(dashboard_lanes.parse_agy_usage(text), [])
        self.assertEqual(dashboard_lanes.parse_agy_disabled(
            text.replace("28%", "disabled")), [])

    def test_parse_agy_usage_skips_disabled(self):
        text = AGY_USAGE_FIXTURE + (
            "Other\tLimit\tdisabled\t2026-10-24T03:07:32Z\n"
        )
        rows = dashboard_lanes.parse_agy_usage(text)
        self.assertEqual(len(rows), 4)

    def test_parse_codex_usage(self):
        rows = dashboard_lanes.parse_codex_usage(CODEX_USAGE_FIXTURE)
        expected = [
            {
                "pool": "ChatGPT Plus five-hour",
                "used_pct": 12.5,
                "resets": "2026-10-17T20:00:00Z",
            },
            {
                "pool": "ChatGPT Plus week",
                "used_pct": 34.0,
                "resets": "2026-10-24T15:00:00Z",
            },
        ]
        self.assertEqual(rows, expected)

    def test_parse_go_usage(self):
        rows = dashboard_lanes.parse_go_usage(GO_USAGE_FIXTURE)
        expected = [
            {
                "pool": "OpenCode Go five-hour",
                "used_pct": 12.3,
                "resets": "2026-10-17T20:00:00Z",
            },
            {
                "pool": "OpenCode Go week",
                "used_pct": 45.6,
                "resets": "2026-10-24T15:00:00Z",
            },
            {
                "pool": "OpenCode Go month",
                "used_pct": 78.9,
                "resets": "2026-11-01T00:00:00Z",
            },
        ]
        self.assertEqual(rows, expected)

    def test_parse_cloudflare_usage(self):
        rows = dashboard_lanes.parse_cloudflare_usage(
            CLOUDFLARE_USAGE_FIXTURE)
        self.assertEqual(rows, [{
            "pool": "Cloudflare Workers AI daily",
            "used_pct": 25.0,
            "resets": "2026-11-03T00:00:00Z",
        }])

    def test_the_childs_bound_is_above_the_meters_request_bound(self):
        bounds = []

        def runner(cmd, **kwargs):
            bounds.append(kwargs["timeout"])
            return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")

        env = types.SimpleNamespace(
            runner=runner, main_repo="/", stderr=io.StringIO())
        dashboard_lanes.read_ollama_meter(env, runner)
        self.assertEqual(len(bounds), 1)
        self.assertGreater(bounds[0], ollama_meter.TIMEOUT_S)

    def test_parse_ollama_usage(self):
        rows = dashboard_lanes.parse_ollama_usage(OLLAMA_USAGE_FIXTURE)
        self.assertEqual(rows, [{
            "pool": "Ollama Pro month",
            "used_pct": 25.0,
            "resets": "2026-12-04T17:17:55Z",
        }])

    def test_parse_ollama_usage_rejects_other_text(self):
        for text in ("", "month  25.0% used  not started\n",
                     "week  25.0% used  resets 2026-12-04T17:17:55Z\n",
                     OLLAMA_USAGE_FIXTURE * 2):
            with self.assertRaises(ValueError, msg=text):
                dashboard_lanes.parse_ollama_usage(text)

    def test_parse_console_balance(self):
        rows = dashboard_lanes.parse_console_balance(CONSOLE_USAGE_FIXTURE)
        self.assertEqual(rows, [{
            "pool": "Anthropic API credit",
            "used_pct": 12.5,
            "resets": "2026-12-10T00:00:00Z",
            "starts": "2026-11-07T01:46:14Z",
        }])

    def test_parse_console_balance_rejects_other_text(self):
        lines = CONSOLE_USAGE_FIXTURE.splitlines(keepends=True)
        for text in ("", lines[0], "".join(lines[:2]),
                     "".join(lines[:2]) + "window x to y\n",
                     "".join(lines[1:]),
                     "week  1.0% used  resets 2026-12-10T00:00:00Z\n"
                     + "".join(lines[1:])):
            with self.assertRaises(ValueError, msg=text):
                dashboard_lanes.parse_console_balance(text)

    def test_the_console_reads_with_record_and_a_bound_above_its_own(self):
        seen = []

        def runner(cmd, **kwargs):
            seen.append((cmd, kwargs["timeout"]))
            return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")

        env = types.SimpleNamespace(
            runner=runner, main_repo="/", stderr=io.StringIO())
        dashboard_lanes.read_console_balance(env, runner)
        self.assertEqual(len(seen), 1)
        self.assertEqual(seen[0][0], CONSOLE_CMD)
        self.assertGreater(seen[0][1], console_balance.TIMEOUT_S)

    def test_parse_cloudflare_usage_rejects_other_text(self):
        for text in ("", "daily  25.0% used  not started\n",
                     "week  25.0% used  resets 2026-11-03T00:00:00Z\n"):
            with self.assertRaises(ValueError):
                dashboard_lanes.parse_cloudflare_usage(text)

    def test_parse_go_usage_not_started_has_no_reset(self):
        rows = dashboard_lanes.parse_go_usage(
            "five-hour   0.0% used  not started\n"
            "week       45.6% used  resets 2026-10-24T15:00:00Z\n"
        )
        self.assertEqual(rows[0]["pool"], "OpenCode Go five-hour")
        self.assertEqual(rows[0]["used_pct"], 0.0)
        self.assertIsNone(rows[0]["resets"])

    def test_parse_go_usage_skips_lines_that_are_not_windows(self):
        rows = dashboard_lanes.parse_go_usage(
            "plan go: allowed, limit not reached\n" + GO_USAGE_FIXTURE
        )
        self.assertEqual(len(rows), 3)

    def test_parse_claude_usage_ignores_model_specific_week(self):
        env = dashboard_lanes.Env.from_environ({"HOME": "/tmp"})
        env.now = lambda: "2026-10-17T15:00:00Z"
        text = CLAUDE_USAGE_FIXTURE + (
            "Currentweek(Fable)\n"
            "0%used\n"
            "ResetsOct23,1am(America/Los_Angeles)\n"
        )
        rows = dashboard_lanes.parse_claude_usage(text, env)
        self.assertEqual(
            [(r["pool"], r["used_pct"]) for r in rows],
            [("Claude session", 1), ("Claude week", 57)],
        )

    def test_parse_claude_usage_without_a_session_line_has_the_week(self):
        env = dashboard_lanes.Env.from_environ({"HOME": "/tmp"})
        env.now = lambda: "2026-11-01T15:00:00Z"
        # What claude_usage prints for the changed panel (recorded 2026-10-31),
        # abridged.
        text = (
            "Current week (all models)\n"
            "\u2588\u2588\u2588 38% used\n"
            "Resets Nov 6, 12am (America/Los_Angeles)\n"
            "What's contributing to your limits usage?\n"
            "Refreshing...\nEsc to cancel\n"
            "5 1:59pm (America/Los_Angeles)\n"
            "Current week (Fable)\n0% used\n"
            "Resets Nov 6, 12am (America/Los_Angeles)\n"
        )
        rows = dashboard_lanes.parse_claude_usage(text, env)
        self.assertEqual(
            [(r["pool"], r["used_pct"]) for r in rows], [("Claude week", 38)])

    def test_parse_claude_usage_partial_panel_has_no_week_row(self):
        env = dashboard_lanes.Env.from_environ({"HOME": "/tmp"})
        env.now = lambda: "2026-10-17T15:00:00Z"
        for text in (
            "Currentweek(allmodels)\nRefreshing...\n",
            "Currentweek(allmodels)\nResetsOct23,1am(America/Los_Angeles)\n",
            "Currentweek(allmodels)\n57%used\nRests Oct23,1am(Amrica/Los)\n",
        ):
            self.assertEqual(
                dashboard_lanes.parse_claude_usage(text, env), [], text
            )

    def claude_rows(self, now, text):
        err = io.StringIO()
        env = dashboard_lanes.Env.from_environ({"HOME": "/tmp"})
        env.now = lambda: now
        env.stderr = err
        rows = dashboard_lanes.parse_claude_usage(text, env)
        return ([(r["pool"], r["used_pct"], r["resets"]) for r in rows],
                err.getvalue())

    def test_a_panel_still_showing_the_ended_week_is_stale(self):
        # Never rolled a year on, to 2027-11-20
        # (docs/plan/notes/f1149-stale-panel.md).
        for now in ("2026-11-20T08:01:01Z", "2026-11-20T08:00:00Z",
                    "2026-11-27T07:59:59Z"):
            with self.subTest(now=now):
                rows, err = self.claude_rows(now, STALE_WEEK_PANEL)
                self.assertEqual(rows, [])
                self.assertIn("stale panel", err)
                self.assertIn("Nov 20, 12am", err)

    def test_a_reset_a_week_ahead_is_the_new_weeks(self):
        # The refresh fires on the quarter hour, so it can read a fresh
        # panel at the reset itself, the next one exactly a week on.
        rows, err = self.claude_rows("2026-11-20T08:00:00Z", NEW_WEEK_PANEL)
        self.assertEqual(rows, [("Claude week", 1, "2026-11-27T08:00:00Z")])
        self.assertEqual(err, "")

    def test_a_reset_a_week_back_is_not_a_stale_panel(self):
        # Neither ahead nor less than a week back: unreadable, not stale.
        rows, err = self.claude_rows("2026-11-27T08:00:00Z", STALE_WEEK_PANEL)
        self.assertEqual(rows, [])
        self.assertIn("not within a week", err)
        self.assertNotIn("stale panel", err)

    def test_a_stale_panel_at_the_turn_of_the_year_is_stale(self):
        # Not a reset on Dec 31 of the year just begun.
        rows, err = self.claude_rows(
            "2027-01-01T08:01:01Z",
            "Current week (all models)\n\u258c 91% used\n"
            "Resets Dec 31, 12am (America/Los_Angeles)\n")
        self.assertEqual(rows, [])
        self.assertIn("stale panel", err)

    def test_a_reset_across_new_year_ahead_takes_next_years_date(self):
        rows, err = self.claude_rows(
            "2026-12-28T15:00:00Z",
            "Current week (all models)\n\u258c 40% used\n"
            "Resets Jan 3, 12am (America/Los_Angeles)\n")
        self.assertEqual(rows, [("Claude week", 40, "2027-01-03T08:00:00Z")])
        self.assertEqual(err, "")

    def test_a_reset_neither_a_week_nor_a_year_back_is_unreadable(self):
        rows, err = self.claude_rows(
            "2026-11-20T08:01:01Z",
            "Current week (all models)\n\u258c 40% used\n"
            "Resets Oct 1, 12am (America/Los_Angeles)\n")
        self.assertEqual(rows, [])
        self.assertIn("Oct 1, 12am", err)

    def test_an_undated_reset_before_midnight_is_tomorrow(self):
        # 23:00 PST: "1am" is two hours on, the next day.
        rows, err = self.claude_rows(
            "2026-11-20T07:00:00Z",
            "Current session\n\u258c 40% used\n"
            "Resets 1am (America/Los_Angeles)\n")
        self.assertEqual(
            rows, [("Claude session", 40, "2026-11-20T09:00:00Z")])
        self.assertEqual(err, "")

    def test_an_undated_reset_at_now_is_today(self):
        # 01:00 PST, the reset instant: today's, which has ended, not
        # tomorrow's a day away (window_open drops a row reset at now).
        rows, err = self.claude_rows(
            "2026-11-20T09:00:00Z",
            "Current session\n\u258c 40% used\n"
            "Resets 1am (America/Los_Angeles)\n")
        self.assertEqual(
            rows, [("Claude session", 40, "2026-11-20T09:00:00Z")])
        self.assertEqual(err, "")

    def test_parse_claude_usage_unparseable_reset_skipped_and_reported(self):
        err = io.StringIO()
        env = dashboard_lanes.Env.from_environ({"HOME": "/tmp"})
        env.now = lambda: "2026-10-17T15:00:00Z"
        env.stderr = err
        fixture_bad_reset = (
            "Currentsession\n"
            "▌ 1%used\n"
            "Resets sometime soon (America/Los_Angeles)\n"
            "Currentweek(allmodels)\n"
            "████████████████████████████▍ 57%used\n"
            "ResetsOct23,1am(Invalid/Zone)\n"
        )
        rows = dashboard_lanes.parse_claude_usage(fixture_bad_reset, env)
        self.assertEqual(rows, [])
        err_lines = [l for l in err.getvalue().splitlines() if l.strip()]
        self.assertEqual(len(err_lines), 2)
        self.assertIn("dashboard_lanes", err_lines[0])
        self.assertIn("dashboard_lanes", err_lines[1])


class SystemdRun:
    """What the launcher returns for a systemd-run: a child that has
    returned (exit `code`, `err` on stderr) or, with `hang`, that does not
    return until it is killed."""

    def __init__(self, code=0, err="", hang=False):
        self.returncode = code
        self.err = err
        self.hang = hang
        self.timeouts = []
        self.killed = False

    def communicate(self, timeout=None):
        self.timeouts.append(timeout)
        if self.hang and not self.killed:
            raise subprocess.TimeoutExpired("systemd-run", timeout)
        return "", self.err

    def kill(self):
        self.killed = True


class QuotaCommandTest(Fixture):

    def setUp(self):
        super().setUp()
        self.env.now = lambda: "2026-10-17T15:00:00Z"
        self.env.environ = {"TZ": "America/Los_Angeles"}
        self.env.state_dir = os.path.join(os.path.dirname(self.dash), "states")
        os.makedirs(self.env.state_dir)
        self.claude_output = CLAUDE_USAGE_FIXTURE
        self.agy_output = AGY_USAGE_FIXTURE
        self.codex_output = CODEX_USAGE_FIXTURE
        self.go_output = GO_USAGE_FIXTURE
        self.cloudflare_output = CLOUDFLARE_USAGE_FIXTURE
        self.cloudflare_fail = False
        self.ollama_output = OLLAMA_USAGE_FIXTURE
        self.console_output = CONSOLE_USAGE_FIXTURE
        self.console_fail = False
        self.ollama_fail = False
        self.claude_fail = False
        self.agy_fail = False
        self.codex_fail = False
        self.go_fail = False
        self.run_calls = []

        def fake_runner(cmd, **kwargs):
            self.run_calls.append((cmd, kwargs))
            if cmd == ["python3", "-I", "tools/agents/claude_usage.py"]:
                self.assertEqual(kwargs.get("cwd"), self.main_repo)
                self.assertEqual(kwargs.get("timeout"), 90)
                if self.claude_fail:
                    raise subprocess.TimeoutExpired(cmd, 90)
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=self.claude_output, stderr=""
                )
            elif cmd == ["agy", "-p", "/usage"]:
                self.assertEqual(kwargs.get("timeout"), 120)
                if self.agy_fail:
                    raise subprocess.CalledProcessError(1, cmd)
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=self.agy_output, stderr=""
                )
            elif cmd == ["python3", "-I", "tools/agents/codex_meter.py",
                         "--json"]:
                self.assertEqual(kwargs.get("cwd"), self.main_repo)
                self.assertEqual(kwargs.get("timeout"), 90)
                if self.codex_fail:
                    return subprocess.CompletedProcess(
                        cmd, 1, stdout="",
                        stderr="codex_meter: no active 'openai' credential"
                    )
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=self.codex_output, stderr=""
                )
            elif cmd == ["python3", "-I", "tools/agents/opencode_go.py"]:
                self.assertEqual(kwargs.get("cwd"), self.main_repo)
                self.assertEqual(kwargs.get("timeout"), 90)
                if self.go_fail:
                    return subprocess.CompletedProcess(
                        cmd, 1, stdout="",
                        stderr="opencode_go: Go status: cannot reach "
                               "opencode.ai: timed out"
                    )
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=self.go_output, stderr=""
                )
            elif cmd == ["python3", "-I", "tools/agents/cloudflare_meter.py"]:
                self.assertEqual(kwargs.get("cwd"), self.main_repo)
                self.assertEqual(kwargs.get("timeout"), 90)
                if self.cloudflare_fail:
                    return subprocess.CompletedProcess(
                        cmd, 1, stdout="",
                        stderr="cloudflare_meter: request failed: URLError"
                    )
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=self.cloudflare_output, stderr=""
                )
            elif cmd == ["python3", "-I", "tools/agents/ollama_meter.py"]:
                self.assertEqual(kwargs.get("cwd"), self.main_repo)
                self.assertEqual(kwargs.get("timeout"), 90)
                if self.ollama_fail:
                    return subprocess.CompletedProcess(
                        cmd, 1, stdout="",
                        stderr="ollama_meter: request failed: URLError"
                    )
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=self.ollama_output, stderr=""
                )
            elif cmd == CONSOLE_CMD:
                self.assertEqual(kwargs.get("cwd"), self.main_repo)
                self.assertEqual(kwargs.get("timeout"), 90)
                if self.console_fail:
                    return subprocess.CompletedProcess(
                        cmd, 2, stdout="",
                        stderr="console_balance: SESSION EXPIRED (the "
                               "Console answered 401)"
                    )
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=self.console_output, stderr=""
                )
            elif cmd == GH_LIST:
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=json.dumps(CI_RUNS), stderr=""
                )
            raise AssertionError("unexpected command: %r" % cmd)

        self.env.runner = fake_runner

    def test_the_agy_meter_gets_no_stdin(self):
        # agy -p /usage given the caller's open stdin can wait on it forever
        # (the hang of 2026-10-27); the prompt is the argument.
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=io.StringIO(), env=self.env
        )
        calls = [kw for cmd, kw in self.run_calls
                 if cmd == ["agy", "-p", "/usage"]]
        self.assertEqual(len(calls), 1)
        self.assertEqual(calls[0].get("stdin"), subprocess.DEVNULL)

    def test_quota_success_writes_quota_and_budget(self):
        out, err = io.StringIO(), io.StringIO()
        code = dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=out, stderr=err,
            env=self.env
        )
        self.assertEqual(code, 0)
        self.assertEqual(out.getvalue(), "")
        self.assertEqual(err.getvalue(), "")

        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            quota_data = json.load(f)
        self.assertEqual(len(quota_data), 14)
        self.assertEqual(quota_data[0]["pool"], "Claude session")
        self.assertEqual(quota_data[1]["pool"], "Claude week")
        self.assertEqual(quota_data[1]["used_pct"], 57)
        self.assertEqual(quota_data[2]["pool"], "Gemini week")
        self.assertEqual(quota_data[6], {
            "pool": "ChatGPT Plus five-hour",
            "used_pct": 12.5,
            "resets": "2026-10-17T20:00:00Z",
        })
        self.assertEqual(quota_data[7], {
            "pool": "ChatGPT Plus week",
            "used_pct": 34.0,
            "resets": "2026-10-24T15:00:00Z",
        })
        self.assertEqual(quota_data[8], {
            "pool": "OpenCode Go five-hour",
            "used_pct": 12.3,
            "resets": "2026-10-17T20:00:00Z",
        })
        self.assertEqual(quota_data[9], {
            "pool": "OpenCode Go week",
            "used_pct": 45.6,
            "resets": "2026-10-24T15:00:00Z",
        })
        self.assertEqual(quota_data[12], {
            "pool": "Ollama Pro month",
            "used_pct": 25.0,
            "resets": "2026-12-04T17:17:55Z",
        })
        self.assertEqual(quota_data[10], {
            "pool": "OpenCode Go month",
            "used_pct": 78.9,
            "resets": "2026-11-01T00:00:00Z",
        })
        self.assertEqual(quota_data[11], {
            "pool": "Cloudflare Workers AI daily",
            "used_pct": 25.0,
            "resets": "2026-11-03T00:00:00Z",
        })

        with open(self.env.path("budget.json"), encoding="utf-8") as f:
            budget_data = json.load(f)
        now_dt = dashboard_lanes.get_current_datetime(self.env)
        expected_label = now_dt.astimezone(
            dashboard_lanes.local_timezone(self.env)
        ).strftime("%a %H:%M")
        self.assertEqual(len(budget_data), 1)
        self.assertEqual(budget_data[0], {
            "when": "2026-10-17T15:00:00Z",
            "label": expected_label,
            "target": None,
            "actual": 57,
        })

    def deferred_coordinator(self, name="foreman-3"):
        """A coordinator whose drainer deferred a batch: its STATE.deferred."""
        state = os.path.join(self.env.state_dir, name + ".session.json")
        self.write(state, "{}\n")
        self.write(state + ".deferred", '{"reason": "over budget"}\n')
        return state

    def run_command(self, name):
        dashboard_lanes.main(
            [name], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=io.StringIO(), env=self.env)

    def quota_with_launches(self, sweep=True):
        """`quota`, then `sweep-deferred` (the refresh unit runs it after the
        refresh folded the reading into the history); the launches."""
        launched = []
        self.env.launcher = lambda cmd, **kwargs: (
            launched.append(cmd),
            SystemdRun() if getattr(self, "fake_systemd_run", False)
            else None)[1]
        self.run_command("quota")
        if sweep:
            self.run_command("sweep-deferred")
        return launched

    def stalled(self):
        try:
            with open(self.env.path("deferred_stalled.json"),
                      encoding="utf-8") as f:
                return json.load(f)
        except FileNotFoundError:
            return None

    def test_a_new_claude_reading_sweeps_the_deferred_coordinators(self):
        state = self.deferred_coordinator()
        self.write(os.path.join(self.env.state_dir, "foreman-4.session.json"),
                   "{}\n")

        launched = self.quota_with_launches()

        sweeps = [c for c in launched if "foreman_session.py" in c[-2]]
        self.assertEqual(len(sweeps), 1, launched)
        self.assertEqual(sweeps[0][-1], state)
        self.assertEqual(sweeps[0][1], "-I")
        self.assertIsNone(self.stalled())

    def test_the_deferred_coordinators_are_swept_by_class_then_age(self):
        # Hoare and Knuth are class 1, Hopper class 2, Lamport class 3
        # (config/priority_classes.toml); within a class the coordinator
        # deferred first goes first (`since`, kept over its later refusals).
        for name, since in (("foreman-11", 1), ("foreman-13", 5),
                            ("foreman-5", 3), ("foreman-8", 2)):
            state = self.deferred_coordinator(name)
            self.write(state + ".deferred",
                       '{"since": %d, "at": 99}\n' % since)

        launched = self.quota_with_launches()

        sweeps = [c[-1] for c in launched if "foreman_session.py" in c[-2]]
        self.assertEqual(
            [os.path.basename(s).split(".")[0] for s in sweeps],
            ["foreman-8", "foreman-13", "foreman-5", "foreman-11"])

    def test_a_deferral_with_no_since_is_ranked_by_its_last_refusal(self):
        state = self.deferred_coordinator("foreman-8")
        self.write(state + ".deferred", '{"at": 7}\n')

        self.assertEqual(dashboard_lanes.deferral_rank(state)[:2], (1, 7))

    def test_a_deferral_that_says_no_time_goes_last_of_its_class(self):
        for text in ('{"reason": "x"}\n', "not json\n", "[1]\n",
                     '{"since": true}\n'):
            state = self.deferred_coordinator("foreman-8")
            self.write(state + ".deferred", text)

            rank = dashboard_lanes.deferral_rank(state)

            self.assertEqual(rank[0], 1, text)
            self.assertEqual(rank[1], float("inf"), text)

    def deferred_launches(self):
        """A deferred launch in the state directory, where foreman.py keeps
        them by default."""
        path = os.path.join(self.env.state_dir, "deferred-launches")
        os.makedirs(path, exist_ok=True)
        self.write(os.path.join(path, "dl-1.json"),
                   '{"id": "dl-1", "argv": ["f"], "since": 1}\n')
        return path

    def test_sweep_deferred_runs_the_sweep_of_the_deferred_launches(self):
        path = self.deferred_launches()
        launched = []
        self.env.launcher = lambda cmd, **kwargs: launched.append(cmd)

        self.run_command("sweep-deferred")

        (cmd,) = launched
        self.assertTrue(cmd[2].endswith("deferred_launch.py"))
        self.assertEqual(cmd[3:], ["--dir", path, "sweep"])

    def test_sweep_deferred_runs_it_whatever_the_claude_reader_did(self):
        self.deferred_launches()
        self.deferred_coordinator()
        self.claude_fail = True
        launched = self.quota_with_launches()

        self.assertEqual(
            len([c for c in launched if "deferred_launch.py" in c[2]]), 1)

    def under_a_unit(self, which="/usr/bin/systemd-run"):
        """The refresh unit's environment (systemd sets INVOCATION_ID for
        a unit's processes): what the sweeps must outlive."""
        self.env.environ = {
            "INVOCATION_ID": "abc", "PATH": "/p", "HOME": "/h",
            "DCFS_DISPATCHER_STATE": "/s", "UNRELATED": "x"}
        patch = mock.patch.object(dashboard_lanes.shutil, "which",
                                  return_value=which)
        patch.start()
        self.addCleanup(patch.stop)

    def check_transient(self, cmd, script):
        # systemd.kill(5): a oneshot unit's end kills every process left in
        # its cgroup, start_new_session or not; systemd-run(1) starts the
        # command in a unit of its own, which the refresh unit does not own.
        # That unit must not kill what the sweep started (a detached run, a
        # drainer) when the sweep itself exits: KillMode=process.
        self.assertEqual(
            cmd[:5], ["/usr/bin/systemd-run", "--user", "--collect",
                      "--quiet", "--no-block"], cmd)
        self.assertIn("--property=KillMode=process", cmd)
        self.assertIn("--expand-environment=no", cmd)
        self.assertIn("--setenv=PATH=/p", cmd)
        self.assertIn("--setenv=HOME=/h", cmd)
        self.assertIn("--setenv=DCFS_DISPATCHER_STATE=/s", cmd)
        self.assertNotIn("--setenv=UNRELATED=x", cmd)
        self.assertNotIn("--setenv=INVOCATION_ID=abc", cmd)
        self.assertTrue(any(c.endswith(script) for c in cmd), cmd)

    def test_a_systemd_run_that_fails_is_reported_not_lost(self):
        self.deferred_launches()
        self.under_a_unit()

        self.env.launcher = lambda cmd, **kwargs: SystemdRun(
            1, "Failed to connect to bus")
        err = io.StringIO()

        dashboard_lanes.main(
            ["sweep-deferred"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=err, env=self.env)

        self.assertIn("systemd-run", err.getvalue())
        self.assertIn("Failed to connect to bus", err.getvalue())

    def test_a_systemd_run_that_hangs_is_killed_reaped_and_reported(self):
        self.deferred_launches()
        self.under_a_unit()
        child = SystemdRun(hang=True)
        self.env.launcher = lambda cmd, **kwargs: child
        err = io.StringIO()

        dashboard_lanes.main(
            ["sweep-deferred"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=err, env=self.env)

        self.assertEqual(
            child.timeouts, [dashboard_lanes.SYSTEMD_RUN_SECONDS, None])
        self.assertTrue(child.killed)
        self.assertIn("did not return in %d s"
                      % dashboard_lanes.SYSTEMD_RUN_SECONDS, err.getvalue())

    def test_systemd_run_is_looked_for_on_the_environments_path(self):
        self.deferred_launches()
        self.under_a_unit()
        self.env.environ["PATH"] = "/the/env/path"
        launched = []
        self.env.launcher = lambda cmd, **kwargs: launched.append(cmd)

        with mock.patch.object(dashboard_lanes.shutil, "which",
                               return_value=None) as which:
            self.run_command("sweep-deferred")

        which.assert_called_with("systemd-run", path="/the/env/path")

    def test_under_a_unit_the_coordinator_sweep_runs_in_a_unit_of_its_own(
            self):
        self.deferred_coordinator()
        self.under_a_unit()
        self.fake_systemd_run = True

        launched = self.quota_with_launches()

        (cmd,) = [c for c in launched if "foreman_session.py" in " ".join(c)]
        self.check_transient(cmd, "foreman_session.py")

    def test_under_a_unit_the_launch_sweep_runs_in_a_unit_of_its_own(self):
        self.deferred_launches()
        self.under_a_unit()
        launched = []
        self.env.launcher = lambda cmd, **kwargs: (
            launched.append(cmd), SystemdRun())[1]

        self.run_command("sweep-deferred")

        (cmd,) = launched
        self.check_transient(cmd, "deferred_launch.py")

    def test_under_a_unit_without_systemd_run_the_sweep_still_runs(self):
        self.deferred_launches()
        self.under_a_unit(which=None)
        launched = []
        self.env.launcher = lambda cmd, **kwargs: launched.append(cmd)

        self.run_command("sweep-deferred")

        (cmd,) = launched
        self.assertTrue(cmd[2].endswith("deferred_launch.py"), cmd)

    # F972 (Main 657): a message that waits in Main's inbox (main.inbox/ in
    # the state directory) is swept like a foreman's: tell.py Main without a
    # message starts Main's drainer if none holds the lock. It is the retry
    # of a batch whose send failed.
    def test_sweep_deferred_sweeps_mains_inbox_when_a_message_waits(self):
        inbox = os.path.join(self.env.state_dir, "main.inbox")
        os.makedirs(inbox)
        self.write(os.path.join(inbox, "%020d" % 1), "Erlang to Main: hi")
        launched = []
        self.env.launcher = lambda cmd, **kwargs: launched.append(cmd)

        self.run_command("sweep-deferred")

        (cmd,) = launched
        self.assertTrue(cmd[2].endswith("tell.py"), cmd)
        self.assertEqual(cmd[3:], ["--state-dir", self.env.state_dir, "Main"])

    def test_under_a_unit_mains_sweep_runs_in_a_unit_of_its_own(self):
        inbox = os.path.join(self.env.state_dir, "main.inbox")
        os.makedirs(inbox)
        self.write(os.path.join(inbox, "%020d" % 1), "hi")
        self.under_a_unit()
        launched = []
        self.env.launcher = lambda cmd, **kwargs: (
            launched.append(cmd), SystemdRun())[1]

        self.run_command("sweep-deferred")

        (cmd,) = launched
        self.check_transient(cmd, "tell.py")

    def test_a_stray_file_in_mains_inbox_is_no_message(self):
        inbox = os.path.join(self.env.state_dir, "main.inbox")
        os.makedirs(inbox)
        self.write(os.path.join(inbox, "notes.txt"), "hi")
        launched = []
        self.env.launcher = lambda cmd, **kwargs: launched.append(cmd)

        self.run_command("sweep-deferred")

        self.assertEqual(launched, [])

    def admission_ledger(self, reservations=None, waiting=None):
        """Write admission's ledger in the state directory.

        It has a set reservation, holder null, of each kind in
        `reservations` (key to kind), and a launch's waiting entry for each
        key in `waiting`.
        """
        created = "2026-11-27T00:00:00+00:00"
        body = {"version": 1, "breaches": {}, "reservations": {
            key: {"owner": "o", "provider": "test", "created_at": created,
                  "charges": {}, "slot_pools": ["one"], "kind": kind,
                  "holder": None}
            for key, kind in (reservations or {}).items()}}
        if waiting:
            body["arrivals"] = len(waiting)
            body["waiting"] = {
                key: {"owner": "o", "kind": "launch", "arrival": arrival,
                      "pools": ["one"], "created_at": created,
                      "argv": ["check", "--reservation-id", key]}
                for arrival, key in enumerate(waiting, 1)}
        self.write(os.path.join(self.env.state_dir,
                                "admission_reservations.json"),
                   json.dumps(body))

    def test_sweep_deferred_runs_the_starter_when_an_entry_waits(self):
        # Admission's refusal leaves an entry of the set and no record; the
        # sweep is its starter.
        self.admission_ledger(waiting=["k1"])
        launched = []
        self.env.launcher = lambda cmd, **kwargs: launched.append(cmd)

        self.run_command("sweep-deferred")

        (cmd,) = launched
        self.assertEqual(cmd[3:], [
            "--dir", os.path.join(self.env.state_dir, "deferred-launches"),
            "sweep"])

    def test_sweep_deferred_runs_the_starter_for_an_unclaimed_reservation(
            self):
        # A join's walk may reserve another caller's entry and leave it
        # unclaimed (holder null) for the next decision's caller.
        self.admission_ledger(reservations={"k1": "launch"})
        launched = []
        self.env.launcher = lambda cmd, **kwargs: launched.append(cmd)

        self.run_command("sweep-deferred")

        self.assertEqual(len(launched), 1)

    def test_an_unclaimed_turn_is_no_work_for_the_starter(self):
        # A turn's reservation is its drainer's to start, and the starter
        # leaves it unclaimed.
        self.admission_ledger(reservations={"t1": "turn"})
        launched = []
        self.env.launcher = lambda cmd, **kwargs: launched.append(cmd)

        self.run_command("sweep-deferred")

        self.assertEqual(launched, [])

    def test_an_unreadable_admission_ledger_is_said_and_starts_nothing(self):
        # A ledger that cannot be read is no answer, not an empty set; nor
        # is one that admission's own reader refuses (Ledger's checks), as
        # an unclaimed reservation or a waiting entry that is not whole.
        for text in ('{"version": 1, "reservations": ', '[]\n',
                     '{"reservations": {"k1": null}}\n',
                     '{"reservations": {"k1": 3}}\n',
                     '{"reservations": "k1"}\n',
                     '{"waiting": "k1"}\n',
                     '{"version": 1, "breaches": {}, "reservations": '
                     '{"k1": {"holder": null}}}\n',
                     '{"version": 1, "breaches": {}, "reservations": {}, '
                     '"waiting": {"k1": {}}}\n'):
            with self.subTest(text=text):
                self.write(os.path.join(self.env.state_dir,
                                        "admission_reservations.json"), text)
                launched, err = [], io.StringIO()
                self.env.launcher = lambda cmd, **kwargs: launched.append(cmd)
                self.env.stderr = err

                dashboard_lanes.sweep_deferred_launches(self.env)

                self.assertEqual(launched, [])
                self.assertIn("admission's ledger", err.getvalue())

    def test_sweep_deferred_with_no_deferred_launch_runs_no_sweep(self):
        launched = []
        self.env.launcher = lambda cmd, **kwargs: launched.append(cmd)

        self.run_command("sweep-deferred")

        self.assertEqual(launched, [])

    def test_quota_alone_does_not_sweep(self):
        # Admission reads pools_history.json, which the refresh writes from
        # quota.json: a sweep before the refresh would judge the old history.
        self.deferred_coordinator()

        launched = self.quota_with_launches(sweep=False)

        self.assertEqual(
            [c for c in launched if "foreman_session.py" in c[-2]], [])

    def test_a_failed_claude_read_with_a_deferred_coordinator_is_loud(self):
        state = self.deferred_coordinator()
        self.claude_fail = True

        launched = self.quota_with_launches()

        self.assertEqual(
            [c for c in launched if "foreman_session.py" in c[-2]], [])
        found = self.stalled()
        self.assertEqual(found["reason"], "reader failed")
        self.assertEqual(found["deferred"], [state])

    def test_a_claude_text_that_does_not_parse_is_a_failed_read(self):
        self.deferred_coordinator()
        self.claude_output = "not the usage panel\n"

        launched = self.quota_with_launches()

        self.assertEqual(
            [c for c in launched if "foreman_session.py" in c[-2]], [])
        self.assertEqual(self.stalled()["reason"], "reader failed")

    def test_no_reading_at_all_is_a_failed_read(self):
        self.deferred_coordinator()
        launched = []
        self.env.launcher = lambda cmd, **kwargs: launched.append(cmd)

        self.run_command("sweep-deferred")

        self.assertEqual(launched, [])
        self.assertEqual(self.stalled()["reason"], "reader failed")

    def test_a_reading_of_hours_ago_is_a_failed_read(self):
        # The timer died: the last good reading no longer says the reader
        # works now.
        self.deferred_coordinator()
        self.quota_with_launches(sweep=False)
        self.env.now = lambda: "2026-10-17T19:00:00Z"
        launched = []
        self.env.launcher = lambda cmd, **kwargs: launched.append(cmd)

        self.run_command("sweep-deferred")

        self.assertEqual(launched, [])
        self.assertEqual(self.stalled()["reason"], "reader failed")

    def test_a_coordinator_without_a_state_file_is_not_swept(self):
        state = self.deferred_coordinator()
        os.unlink(state)

        launched = self.quota_with_launches()

        self.assertEqual(launched, [])
        self.assertIsNone(self.stalled())

    def test_a_good_reading_clears_the_stalled_notice(self):
        self.deferred_coordinator()
        self.claude_fail = True
        self.quota_with_launches()
        self.claude_fail = False

        self.quota_with_launches()

        self.assertIsNone(self.stalled())

    def test_a_failed_claude_read_with_nothing_deferred_says_nothing(self):
        self.claude_fail = True

        self.quota_with_launches()

        self.assertIsNone(self.stalled())

    def test_quota_retains_previous_rows_on_meter_failure(self):
        # First run succeeds.
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=io.StringIO(), env=self.env
        )
        # Claude meter now fails, agy succeeds with updated remaining.
        self.claude_fail = True
        self.agy_output = (
            "Gemini Models\tWeekly Limit Remaining\t50%\t2026-10-24T03:07:32Z\n"
        )
        err = io.StringIO()
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=err, env=self.env
        )
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            quota_data = {r["pool"]: r for r in json.load(f)}
        # Claude retained old rows.
        self.assertEqual(quota_data["Claude session"]["used_pct"], 1)
        self.assertEqual(quota_data["Claude week"]["used_pct"], 57)
        # agy updated.
        self.assertEqual(quota_data["Gemini week"]["used_pct"], 50)
        # Error is reported to stderr naming the command.
        err_output = err.getvalue()
        self.assertIn("dashboard_lanes", err_output)
        self.assertIn("claude_usage.py", err_output)

    def kept_session(self, resets, panel_reads=False):
        """quota.json's rows after a run, when the file held a session row
        reset at `resets` and a week row. The Claude meter fails, so only
        the reset decides what is kept; with `panel_reads` its panel reads
        the week and draws no session window."""
        os.makedirs(os.path.dirname(self.env.path("quota.json")),
                    exist_ok=True)
        with open(self.env.path("quota.json"), "w", encoding="utf-8") as f:
            json.dump([{"pool": "Claude session", "used_pct": 27,
                        "resets": resets},
                       {"pool": "Claude week", "used_pct": 57,
                        "resets": "2026-10-23T08:00:00Z"}], f)
        week = CLAUDE_USAGE_FIXTURE.index("Currentweek")
        self.claude_output = CLAUDE_USAGE_FIXTURE[week:]
        self.claude_fail = not panel_reads
        self.err = io.StringIO()
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=self.err, env=self.env
        )
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            return {r["pool"]: r for r in json.load(f)}

    def test_a_kept_row_that_is_not_an_object_is_cleared(self):
        # A row that is not an object is no reading: the run drops it and
        # keeps the rows it can read.
        os.makedirs(os.path.dirname(self.env.path("quota.json")),
                    exist_ok=True)
        with open(self.env.path("quota.json"), "w", encoding="utf-8") as f:
            json.dump([1, {"pool": "Claude week", "used_pct": 57,
                           "resets": "2026-10-23T08:00:00Z"}], f)
        self.claude_fail = True
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=io.StringIO(), env=self.env
        )
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            rows = json.load(f)
        self.assertTrue(all(isinstance(r, dict) for r in rows), rows)
        self.assertIn("Claude week", [r["pool"] for r in rows])

    def test_a_kept_row_whose_reset_has_passed_is_dropped(self):
        # F966: the panel stopped drawing "Current session", and the row
        # kept from 11-01 was rewritten as current every refresh.
        rows = self.kept_session("2026-10-01T02:00:00Z")
        self.assertNotIn("Claude session", rows)
        self.assertIn("Claude week", rows)

    def test_a_kept_row_whose_reset_is_now_is_dropped(self):
        self.assertNotIn("Claude session",
                         self.kept_session("2026-10-17T15:00:00Z"))

    def test_a_kept_row_whose_reset_is_a_second_away_stays(self):
        rows = self.kept_session("2026-10-17T15:00:01Z")
        self.assertEqual(rows["Claude session"]["used_pct"], 27)

    def test_a_reset_without_an_offset_is_utc(self):
        self.assertNotIn("Claude session",
                         self.kept_session("2026-10-17T15:00:00"))
        self.assertIn("Claude session",
                      self.kept_session("2026-10-17T15:00:01"))

    def test_an_unreadable_reset_drops_its_row_and_says_so(self):
        # A row whose reset cannot be read cannot show its window open:
        # it is dropped like an ended one, and the run goes on.
        for resets in ("soon", 123, "", 0, False, []):
            with self.subTest(resets=resets):
                rows = self.kept_session(resets)
                self.assertNotIn("Claude session", rows)
                self.assertIn("Claude week", rows)
                self.assertIn("Claude session", self.err.getvalue())

    def test_a_window_its_read_meter_no_longer_reports_is_dropped(self):
        # F966 (Main 449): the panel reads the week but draws no session
        # window: the session row goes, though its reset is still ahead.
        rows = self.kept_session("2026-10-17T18:00:00Z", panel_reads=True)
        self.assertNotIn("Claude session", rows)
        self.assertEqual(rows["Claude week"]["used_pct"], 57)

    def test_a_failed_meter_keeps_a_window_whose_reset_is_ahead(self):
        rows = self.kept_session("2026-10-17T18:00:00Z")
        self.assertEqual(rows["Claude session"]["used_pct"], 27)

    def quota_pools(self):
        """The pools of quota.json after one quota run."""
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=io.StringIO(), env=self.env)
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            return [r["pool"] for r in json.load(f)]

    def test_an_agy_window_no_longer_reported_is_dropped(self):
        # A meter can stop listing a window (F966).
        self.assertIn("agy Claude/GPT five-hour", self.quota_pools())
        self.agy_output = "".join(
            line + "\n" for line in AGY_USAGE_FIXTURE.splitlines()
            if "Five Hour" not in line or "Claude" not in line)
        pools = self.quota_pools()
        self.assertNotIn("agy Claude/GPT five-hour", pools)
        self.assertIn("Gemini week", pools)

    def test_a_saved_argon_row_is_dropped_without_new_meter_readings(self):
        current = {"pool": "Claude session", "used_pct": 27,
                   "resets": "2099-01-01T00:00:00Z"}
        os.makedirs(os.path.dirname(self.env.path("quota.json")),
                    exist_ok=True)
        with open(self.env.path("quota.json"), "w", encoding="utf-8") as f:
            json.dump([{"pool": "Gemini 4 Argon week", "used_pct": 72,
                        "resets": "2099-01-01T00:00:00Z"}, current], f)
        self.claude_fail = True
        self.agy_output = ""

        dashboard_lanes.quota(self.env)

        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            rows = {r["pool"]: r for r in json.load(f)}
        self.assertNotIn("Gemini 4 Argon week", rows)
        self.assertEqual(rows["Claude session"], current)

    def test_a_saved_argon_row_is_dropped_with_fresh_gemini_readings(self):
        # Pins quota()'s r["pool"] in POOL_ORDER filter in dashboard_lanes.py.
        os.makedirs(os.path.dirname(self.env.path("quota.json")),
                    exist_ok=True)
        with open(self.env.path("quota.json"), "w", encoding="utf-8") as f:
            json.dump([{"pool": "Gemini 4 Argon week", "used_pct": 72,
                        "resets": "2099-01-01T00:00:00Z"}], f)
        self.claude_fail = True
        self.agy_output = AGY_USAGE_FIXTURE
        pools = self.quota_pools()
        self.assertNotIn("Gemini 4 Argon week", pools)
        self.assertIn("Gemini week", pools)

    def test_a_row_with_no_reset_is_a_window_not_begun_and_stays(self):
        # parse_go_usage gives the unstarted Go five-hour window no reset.
        rows = self.kept_session(None)
        self.assertEqual(rows["Claude session"]["used_pct"], 27)

    def test_failing_plus_meter_drops_only_its_rows(self):
        self.codex_fail = True
        err = io.StringIO()
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=err, env=self.env
        )
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            pools = [r["pool"] for r in json.load(f)]
        # The Plus rows are out; the other meters' rows are kept.
        self.assertNotIn("ChatGPT Plus five-hour", pools)
        self.assertNotIn("ChatGPT Plus week", pools)
        self.assertIn("Claude week", pools)
        self.assertIn("OpenCode Go five-hour", pools)
        self.assertIn("OpenCode Go week", pools)
        self.assertIn("OpenCode Go month", pools)
        # The failure is one line naming the meter.
        lines = [line for line in err.getvalue().splitlines()
                 if line.strip()]
        self.assertEqual(len(lines), 1)
        self.assertIn("codex_meter.py", lines[0])

    def test_failing_go_meter_drops_only_its_rows(self):
        self.go_fail = True
        err = io.StringIO()
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=err, env=self.env
        )
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            pools = [r["pool"] for r in json.load(f)]
        # The Go rows are out; the other meters' rows are kept.
        self.assertNotIn("OpenCode Go five-hour", pools)
        self.assertNotIn("OpenCode Go week", pools)
        self.assertNotIn("OpenCode Go month", pools)
        self.assertIn("Claude week", pools)
        self.assertIn("ChatGPT Plus five-hour", pools)
        self.assertIn("ChatGPT Plus week", pools)
        # The failure is one line naming the meter.
        lines = [line for line in err.getvalue().splitlines()
                 if line.strip()]
        self.assertEqual(len(lines), 1)
        self.assertIn("opencode_go.py", lines[0])

    def test_failing_cloudflare_meter_drops_only_its_row(self):
        self.cloudflare_fail = True
        err = io.StringIO()
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=err, env=self.env
        )
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            pools = [r["pool"] for r in json.load(f)]
        self.assertNotIn("Cloudflare Workers AI daily", pools)
        self.assertIn("OpenCode Go week", pools)
        self.assertIn("Claude week", pools)
        lines = [line for line in err.getvalue().splitlines()
                 if line.strip()]
        self.assertEqual(len(lines), 1)
        self.assertIn("cloudflare_meter.py", lines[0])

    # Every meter's `meter` in pools.toml but Ollama's.
    NOT_OLLAMA = ("claude_usage", "agy", "codex", "opencode_go",
                  "cloudflare", "console_balance")
    OLLAMA = ["python3", "-I", "tools/agents/ollama_meter.py"]

    def pools_naming(self, meters):
        """$DCFS_POOLS: a pools.toml of one pool for each of `meters`."""
        path = os.path.join(os.path.dirname(self.dash), "pools.toml")
        self.write(path, "".join(
            '[[pool]]\nname = "%s pool"\nmeter = "%s"\n\n' % (meter, meter)
            for meter in meters))
        self.env.environ["DCFS_POOLS"] = path

    def quota_rows(self, err):
        code = dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=err, env=self.env)
        self.assertEqual(code, 0)
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            return {r["pool"]: r for r in json.load(f)}

    def test_a_meter_no_pool_names_is_not_run(self):
        # F1234: russ cancelled the MiniMax plan and its pools left the
        # local pools.toml, but its meter still ran at every refresh.
        self.pools_naming(self.NOT_OLLAMA)
        err = io.StringIO()
        rows = self.quota_rows(err)
        self.assertEqual(err.getvalue(), "")
        self.assertNotIn(self.OLLAMA, [cmd for cmd, _ in self.run_calls])
        self.assertNotIn("Ollama Pro month", rows)
        self.assertIn("Cloudflare Workers AI daily", rows)

    def test_a_kept_row_of_a_meter_no_pool_names_is_dropped(self):
        # A failed meter keeps its rows while their windows are open; a
        # meter no pool names keeps none.
        os.makedirs(self.dash, exist_ok=True)
        self.write(self.env.path("quota.json"), json.dumps([
            {"pool": "Ollama Pro month", "used_pct": 25.0,
             "resets": "2026-12-04T17:17:55Z"},
            {"pool": "Cloudflare Workers AI daily", "used_pct": 10,
             "resets": "2026-10-18T00:00:00Z"}]))
        self.pools_naming(self.NOT_OLLAMA)
        self.cloudflare_fail = True
        rows = self.quota_rows(io.StringIO())
        self.assertNotIn("Ollama Pro month", rows)
        self.assertEqual(rows["Cloudflare Workers AI daily"]["used_pct"], 10)

    def test_unreadable_pools_run_every_meter(self):
        # A pools.toml that cannot be read names no meter, but stops no
        # reading: every meter runs, as before F1234, and stderr says so.
        for name, text in (("bad toml", "[[pool]\n"), ("missing", None)):
            with self.subTest(name):
                self.run_calls.clear()
                path = os.path.join(os.path.dirname(self.dash), name)
                if text is not None:
                    self.write(path, text)
                self.env.environ["DCFS_POOLS"] = path
                err = io.StringIO()
                rows = self.quota_rows(err)
                self.assertIn(self.OLLAMA,
                              [cmd for cmd, _ in self.run_calls])
                self.assertIn("Ollama Pro month", rows)
                self.assertIn("pools", err.getvalue())
                self.assertIn("every meter runs", err.getvalue())

    def test_the_default_pools_file_named_another_way_may_be_missing(self):
        # As model_chain.load_config (dashboard.load_pools): only the
        # default file may be missing, compared as a normalized path.
        home = os.path.dirname(self.dash)
        self.env.environ["HOME"] = home
        self.env.environ["DCFS_POOLS"] = os.path.join(
            home, ".config", ".", "dcfs", "pools.toml")
        err = io.StringIO()
        rows = self.quota_rows(err)
        self.assertEqual(err.getvalue(), "")
        self.assertIn("Ollama Pro month", rows)

    def test_pools_that_are_not_tables_run_every_meter(self):
        # A `pool` that is no list of tables (TypeError on iterating it or
        # on hashing a meter, AttributeError on a pool that is no table)
        # names no meter: every meter runs, as for a file that is no TOML.
        for name, text in (("not a list", "pool = 3\n"),
                           ("not tables", 'pool = ["x"]\n'),
                           ("meter not a name",
                            "[[pool]]\nname = \"p\"\nmeter = [1]\n")):
            with self.subTest(name):
                self.run_calls.clear()
                path = os.path.join(os.path.dirname(self.dash), "pools.toml")
                self.write(path, text)
                self.env.environ["DCFS_POOLS"] = path
                err = io.StringIO()
                rows = self.quota_rows(err)
                self.assertIn(self.OLLAMA,
                              [cmd for cmd, _ in self.run_calls])
                self.assertIn("Ollama Pro month", rows)
                self.assertIn("every meter runs", err.getvalue())

    def test_failing_ollama_meter_drops_only_its_row(self):
        self.ollama_fail = True
        err = io.StringIO()
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=err, env=self.env
        )
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            pools = [r["pool"] for r in json.load(f)]
        self.assertNotIn("Ollama Pro month", pools)
        self.assertIn("Cloudflare Workers AI daily", pools)
        lines = [line for line in err.getvalue().splitlines()
                 if line.strip()]
        self.assertEqual(len(lines), 1)
        self.assertIn("ollama_meter.py", lines[0])

    def test_an_expired_console_session_adds_no_row_and_says_so(self):
        self.console_fail = True
        err = io.StringIO()
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=err, env=self.env
        )
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            pools = [r["pool"] for r in json.load(f)]
        self.assertNotIn("Anthropic API credit", pools)
        self.assertIn("Ollama Pro month", pools)
        self.assertIn("SESSION EXPIRED", err.getvalue())

    def test_an_earlier_console_row_stays_when_the_session_expires(self):
        # As with every meter: quota.json keeps the row it holds; its age is
        # the file's own reading time.
        os.makedirs(os.path.dirname(self.env.path("quota.json")),
                    exist_ok=True)
        with open(self.env.path("quota.json"), "w", encoding="utf-8") as f:
            json.dump([{"pool": "Anthropic API credit", "used_pct": 1.0,
                        "resets": "2026-12-10T00:00:00Z",
                        "starts": "2026-11-07T01:46:14Z"}], f)
        self.console_fail = True
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=io.StringIO(), env=self.env
        )
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            rows = {r["pool"]: r for r in json.load(f)}
        self.assertEqual(rows["Anthropic API credit"]["used_pct"], 1.0)

    def test_the_consoles_row_carries_where_its_window_began(self):
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=io.StringIO(), env=self.env
        )
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            rows = {r["pool"]: r for r in json.load(f)}
        self.assertEqual(rows["Anthropic API credit"]["starts"],
                         "2026-11-07T01:46:14Z")

    def test_cloudflare_meter_with_a_bad_line_is_noted_and_drops_its_row(
            self):
        self.cloudflare_output = "daily  lots used\n"
        err = io.StringIO()
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=err, env=self.env
        )
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            pools = [r["pool"] for r in json.load(f)]
        self.assertNotIn("Cloudflare Workers AI daily", pools)
        self.assertIn("OpenCode Go week", pools)
        lines = [line for line in err.getvalue().splitlines()
                 if line.strip()]
        self.assertEqual(len(lines), 1)
        self.assertIn("parse cloudflare_meter", lines[0])

    def test_unparseable_plus_output_is_noted_and_drops_its_rows(self):
        self.codex_output = "not json"
        err = io.StringIO()
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=err, env=self.env
        )
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            pools = [r["pool"] for r in json.load(f)]
        self.assertNotIn("ChatGPT Plus five-hour", pools)
        self.assertNotIn("ChatGPT Plus week", pools)
        self.assertIn("Claude week", pools)
        self.assertIn("OpenCode Go week", pools)
        self.assertIn("parse codex_meter", err.getvalue())

    def test_plus_panel_with_null_windows_is_noted_and_drops_its_rows(self):
        # A well-formed JSON object the parser cannot use (null
        # windows) raises TypeError, not ValueError: it must drop only
        # the Plus rows with the one-line note, not abort the whole
        # quota run.
        self.codex_output = json.dumps({"windows": None})
        err = io.StringIO()
        code = dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=err, env=self.env
        )
        self.assertEqual(code, 0)
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            pools = [r["pool"] for r in json.load(f)]
        self.assertNotIn("ChatGPT Plus five-hour", pools)
        self.assertNotIn("ChatGPT Plus week", pools)
        self.assertIn("Claude week", pools)
        self.assertIn("OpenCode Go week", pools)
        # The note is one line naming the parser.
        lines = [line for line in err.getvalue().splitlines()
                 if line.strip()]
        self.assertEqual(len(lines), 1)
        self.assertIn("parse codex_meter", lines[0])

    def test_go_meter_with_no_window_lines_is_noted_and_drops_its_rows(self):
        # The meter exits 0 but prints no window lines (empty, or a
        # changed format): the Go rows drop out with a one-line note.
        self.go_output = ""
        err = io.StringIO()
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=err, env=self.env
        )
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            pools = [r["pool"] for r in json.load(f)]
        self.assertNotIn("OpenCode Go five-hour", pools)
        self.assertNotIn("OpenCode Go week", pools)
        self.assertNotIn("OpenCode Go month", pools)
        self.assertIn("Claude week", pools)
        self.assertIn("ChatGPT Plus week", pools)
        # The note is one line naming the parser, not the meter command.
        lines = [line for line in err.getvalue().splitlines()
                 if line.strip()]
        self.assertEqual(len(lines), 1)
        self.assertIn("parse opencode_go", lines[0])

    def run_quota(self):
        err = io.StringIO()
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=err, env=self.env
        )
        with open(self.env.path("budget.json"), encoding="utf-8") as f:
            return json.load(f), err.getvalue()

    def budget_row(self, when, actual, label="x", target=None):
        return {"when": when, "label": label, "target": target,
                "actual": actual}

    def test_lower_reading_in_same_window_is_refused(self):
        os.makedirs(self.dash, exist_ok=True)
        self.write(self.env.path("budget.json"), json.dumps([
            self.budget_row("2026-10-17T07:00:00Z", 80),
        ]))
        self.write(self.env.path("quota.json"), json.dumps([{
            "pool": "Claude week", "used_pct": 80,
            "resets": "2026-10-23T08:00:00Z",
        }]))
        budget, err = self.run_quota()
        self.assertEqual([r["actual"] for r in budget], [80])
        self.assertIn("Claude week", err)
        self.assertIn("57", err)
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            weeks = [r for r in json.load(f) if r["pool"] == "Claude week"]
        self.assertEqual([r["used_pct"] for r in weeks], [80])

    def test_small_falls_survive_quota_and_history_cleanup(self):
        # Russ's agy falls were 1 point (2026-10-24); the requested
        # tolerance is 2 points, not permission to accept larger misreads.
        os.makedirs(self.dash, exist_ok=True)
        for peak in (58, 59):
            with self.subTest(peak=peak):
                self.write(self.env.path("budget.json"), json.dumps([
                    self.budget_row("2026-10-17T07:00:00Z", peak),
                    self.budget_row("2026-10-17T08:00:00Z", 57),
                ]))
                budget, err = self.run_quota()
                self.assertEqual([r["actual"] for r in budget], [peak, 57, 57])
                self.assertIn("Claude week", err)
                self.assertIn("fell by %d points" % (peak - 57), err)
                self.assertNotIn("refused", err)
                self.assertNotIn("dropped", err)
                with open(self.env.path("quota.json"), encoding="utf-8") as f:
                    week = next(r for r in json.load(f)
                                if r["pool"] == "Claude week")
                self.assertEqual(week["used_pct"], 57)

    def test_window_starts_exactly_seven_days_before_the_reset(self):
        os.makedirs(self.dash, exist_ok=True)
        for when, actuals in (("2026-10-16T08:00:00Z", [95]),
                              ("2026-10-16T07:59:59Z", [95, 57])):
            self.write(self.env.path("budget.json"), json.dumps([
                self.budget_row(when, 95),
            ]))
            budget, _ = self.run_quota()
            self.assertEqual([r["actual"] for r in budget], actuals, when)

    def test_rows_with_a_missing_or_naive_when_are_kept(self):
        os.makedirs(self.dash, exist_ok=True)
        no_when = {"label": "x", "target": 5, "actual": 3}
        naive = self.budget_row("2026-10-17T07:00:00", 99)
        unparseable = self.budget_row("soon", 99)
        self.write(self.env.path("budget.json"), json.dumps(
            [no_when, naive, unparseable,
             self.budget_row("2026-10-17T08:00:00Z", 10)]))
        budget, err = self.run_quota()
        for row in (no_when, naive, unparseable):
            self.assertIn(row, budget)
        self.assertEqual(
            sorted(r["actual"] for r in budget), [3, 10, 57, 99, 99]
        )
        self.assertEqual(err, "")

    def test_reading_in_a_new_window_may_be_lower(self):
        os.makedirs(self.dash, exist_ok=True)
        self.write(self.env.path("budget.json"), json.dumps([
            self.budget_row("2026-10-10T07:00:00Z", 95),
        ]))
        budget, err = self.run_quota()
        self.assertEqual([r["actual"] for r in budget], [95, 57])
        self.assertEqual(err, "")

    def record_reset(self, at, pool="Claude week"):
        self.write(self.env.path("meter_resets.json"), json.dumps([
            {"pool": pool, "at": at, "by": "russ",
             "why": "Max weekly reset token"}]))

    def test_a_recorded_reset_lets_a_lower_reading_in(self):
        # F1057: a reset token zeroes the week without moving its reset
        # time; the recorded event makes the fall a real one.
        os.makedirs(self.dash, exist_ok=True)
        self.write(self.env.path("budget.json"), json.dumps([
            self.budget_row("2026-10-17T07:00:00Z", 80),
        ]))
        self.record_reset("2026-10-17T12:00:00Z")
        budget, err = self.run_quota()
        self.assertEqual([r["actual"] for r in budget], [80, 57])
        self.assertNotIn("refused", err)
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            week = next(r for r in json.load(f) if r["pool"] == "Claude week")
        self.assertEqual(week["used_pct"], 57)

    def test_a_reset_before_the_peak_does_not_excuse_a_fall(self):
        os.makedirs(self.dash, exist_ok=True)
        self.write(self.env.path("budget.json"), json.dumps([
            self.budget_row("2026-10-17T07:00:00Z", 80),
        ]))
        for at, pool in (("2026-10-17T06:00:00Z", "Claude week"),
                         ("2026-10-17T12:00:00Z", "Gemini week"),
                         ("2026-10-15T12:00:00Z", "Claude week")):
            with self.subTest(at=at, pool=pool):
                self.record_reset(at, pool)
                budget, err = self.run_quota()
                self.assertEqual([r["actual"] for r in budget], [80])
                self.assertIn("refused Claude week 57%", err)

    def test_rows_after_a_recorded_reset_are_not_regressions(self):
        os.makedirs(self.dash, exist_ok=True)
        self.write(self.env.path("budget.json"), json.dumps([
            self.budget_row("2026-10-17T07:00:00Z", 80),
            self.budget_row("2026-10-17T13:00:00Z", 30),
        ]))
        self.record_reset("2026-10-17T12:00:00Z")
        budget, err = self.run_quota()
        self.assertEqual([r["actual"] for r in budget], [80, 30, 57])
        self.assertNotIn("dropped", err)
        self.assertNotIn("refused", err)

    def test_an_unreadable_reset_record_excuses_nothing(self):
        os.makedirs(self.dash, exist_ok=True)
        self.write(self.env.path("budget.json"), json.dumps([
            self.budget_row("2026-10-17T07:00:00Z", 80),
        ]))
        self.write(self.env.path("meter_resets.json"), "{not json")
        budget, err = self.run_quota()
        self.assertEqual([r["actual"] for r in budget], [80])
        self.assertIn("refused Claude week 57%", err)
        self.assertIn("meter_resets.json", err)

    def test_a_week_rollover_needs_no_recorded_reset(self):
        # The readings of 2026-11-20 (docs/plan/notes/f1149-stale-panel.md)
        # with no meter_resets.json: the old week at 91%, the stale panel a
        # minute after its reset, then the new week at 1%.
        os.makedirs(self.dash, exist_ok=True)
        self.write(self.env.path("budget.json"), json.dumps([
            self.budget_row("2026-11-20T07:45:00Z", 91),
        ]))
        self.write(self.env.path("quota.json"), json.dumps([{
            "pool": "Claude week", "used_pct": 91,
            "resets": "2026-11-20T08:00:00Z",
            "read_at": "2026-11-20T07:45:00Z",
        }]))
        self.env.now = lambda: "2026-11-20T08:01:01Z"
        self.claude_output = STALE_WEEK_PANEL
        budget, err = self.run_quota()
        self.assertEqual([r["actual"] for r in budget], [91])
        self.assertIn("stale panel", err)
        # The old week's row ended at its reset (window_open), and the
        # stale panel gives no new one.
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            self.assertNotIn("Claude week", [r["pool"] for r in json.load(f)])
        self.env.now = lambda: "2026-11-20T09:45:00Z"
        self.claude_output = NEW_WEEK_PANEL
        budget, err = self.run_quota()
        self.assertEqual([r["actual"] for r in budget], [91, 1])
        self.assertNotIn("refused", err)
        self.assertEqual(self.week_row()["resets"], "2026-11-27T08:00:00Z")
        self.assertFalse(os.path.exists(self.env.path("meter_resets.json")))

    def test_a_stale_panel_leaves_an_open_week_row(self):
        # Not dropped as unreported; a row whose reset has passed is
        # dropped anyway (test_a_week_rollover_needs_no_recorded_reset).
        os.makedirs(self.dash, exist_ok=True)
        kept = {"pool": "Claude week", "used_pct": 1,
                "resets": "2026-11-27T08:00:00Z",
                "read_at": "2026-11-20T08:30:00Z"}
        self.write(self.env.path("quota.json"), json.dumps([kept]))
        self.env.now = lambda: "2026-11-20T08:45:00Z"
        self.claude_output = (
            "Current session\n\u258c 5% used\n"
            "Resets 4am (America/Los_Angeles)\n" + STALE_WEEK_PANEL)
        _, err = self.run_quota()
        self.assertIn("stale panel", err)
        self.assertEqual(self.week_row(), kept)

    def test_a_stale_row_already_in_budget_is_cleared_by_a_reset(self):
        # budget.json as the stale panel left it on 2026-11-20, with the
        # reset Main recorded at 11:13:04Z.
        os.makedirs(self.dash, exist_ok=True)
        self.write(self.env.path("budget.json"), json.dumps([
            self.budget_row("2026-11-20T07:45:00Z", 91),
            self.budget_row("2026-11-20T08:01:01Z", 91),
        ]))
        self.record_reset("2026-11-20T11:13:04Z")
        self.env.now = lambda: "2026-11-20T11:30:00Z"
        self.claude_output = NEW_WEEK_PANEL
        budget, err = self.run_quota()
        self.assertEqual([r["actual"] for r in budget], [91, 91, 1])
        self.assertNotIn("refused", err)

    def test_meter_reset_records_who_and_why_at_now(self):
        os.makedirs(self.dash, exist_ok=True)
        out, err = io.StringIO(), io.StringIO()
        dashboard_lanes.main(
            ["meter-reset", "Claude week", "russ", "Max", "reset", "token"],
            stdin=io.StringIO(""), stdout=out, stderr=err, env=self.env)
        self.assertEqual(err.getvalue(), "")
        with open(self.env.path("meter_resets.json"), encoding="utf-8") as f:
            self.assertEqual(json.load(f), [{
                "pool": "Claude week", "at": self.env.current_time(),
                "by": "russ", "why": "Max reset token"}])
        self.assertIn("Claude week", out.getvalue())

    def test_a_failed_read_after_a_reset_adds_no_budget_row(self):
        # The kept quota.json row (99% from before the reset) must not
        # enter budget.json dated now: it would be the peak since the
        # reset and refuse every later reading (F1057).
        os.makedirs(self.dash, exist_ok=True)
        self.write(self.env.path("budget.json"), json.dumps([
            self.budget_row("2026-10-17T07:00:00Z", 99),
        ]))
        self.write(self.env.path("quota.json"), json.dumps([{
            "pool": "Claude week", "used_pct": 99,
            "resets": "2026-10-23T08:00:00Z",
            "read_at": "2026-10-17T07:00:00Z",
        }]))
        self.record_reset("2026-10-17T12:00:00Z")
        self.claude_fail = True
        budget, _ = self.run_quota()
        self.assertEqual([r["actual"] for r in budget], [99])
        self.claude_fail = False
        budget, err = self.run_quota()
        self.assertEqual([r["actual"] for r in budget], [99, 57])
        self.assertNotIn("refused", err)

    def week_row(self):
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            return next(r for r in json.load(f) if r["pool"] == "Claude week")

    def test_the_week_row_says_when_it_was_read(self):
        # A kept row keeps its own read time, so the pools do not date it
        # by quota.json's fresh modification time (F966, F1057).
        os.makedirs(self.dash, exist_ok=True)
        self.run_quota()
        self.assertEqual(self.week_row()["read_at"], "2026-10-17T15:00:00Z")
        self.claude_fail = True
        self.env.now = lambda: "2026-10-17T16:00:00Z"
        self.run_quota()
        self.assertEqual(self.week_row()["read_at"], "2026-10-17T15:00:00Z")

    def test_a_kept_row_without_a_read_time_takes_the_files_old_one(self):
        os.makedirs(self.dash, exist_ok=True)
        path = self.env.path("quota.json")
        self.write(path, json.dumps([{
            "pool": "Claude week", "used_pct": 99,
            "resets": "2026-10-23T08:00:00Z"}]))
        old = datetime.datetime(2026, 10, 17, 9, 0,
                                tzinfo=datetime.timezone.utc).timestamp()
        os.utime(path, (old, old))
        self.claude_fail = True
        self.run_quota()
        self.assertEqual(self.week_row()["read_at"], "2026-10-17T09:00:00Z")

    def test_meter_reset_refuses_a_pool_it_does_not_know(self):
        os.makedirs(self.dash, exist_ok=True)
        err = io.StringIO()
        dashboard_lanes.main(
            ["meter-reset", "claude week", "russ", "token"],
            stdin=io.StringIO(""), stdout=io.StringIO(), stderr=err,
            env=self.env)
        self.assertFalse(os.path.exists(self.env.path("meter_resets.json")))
        self.assertIn("claude week", err.getvalue())
        self.assertIn("Claude week", err.getvalue())

    def test_meter_reset_keeps_a_record_it_cannot_read(self):
        # Writing over it would lose its entries; the error says which
        # file to repair.
        os.makedirs(self.dash, exist_ok=True)
        path = self.env.path("meter_resets.json")
        self.write(path, "{not json")
        err = io.StringIO()
        dashboard_lanes.main(
            ["meter-reset", "Claude week", "russ", "token"],
            stdin=io.StringIO(""), stdout=io.StringIO(), stderr=err,
            env=self.env)
        with open(path, encoding="utf-8") as f:
            self.assertEqual(f.read(), "{not json")
        self.assertIn(path, err.getvalue())

    def test_an_unreadable_record_keeps_the_rows_after_a_reset(self):
        # Without the record a post-reset row looks like a regression; it
        # must not be deleted for good (F1057).
        os.makedirs(self.dash, exist_ok=True)
        self.write(self.env.path("budget.json"), json.dumps([
            self.budget_row("2026-10-17T07:00:00Z", 80),
            self.budget_row("2026-10-17T13:00:00Z", 30),
        ]))
        # The kept week row makes the run rewrite budget.json.
        self.write(self.env.path("quota.json"), json.dumps([{
            "pool": "Claude week", "used_pct": 30,
            "resets": "2026-10-23T08:00:00Z",
            "read_at": "2026-10-17T13:00:00Z",
        }]))
        self.write(self.env.path("meter_resets.json"), "{not json")
        budget, err = self.run_quota()
        self.assertEqual([r["actual"] for r in budget], [80, 30])
        self.assertIn("refused Claude week 57%", err)
        self.assertEqual(err.count("meter_resets.json"), 1)

    def test_each_unusable_reset_entry_is_named(self):
        os.makedirs(self.dash, exist_ok=True)
        self.write(self.env.path("budget.json"), json.dumps([
            self.budget_row("2026-10-17T07:00:00Z", 80),
        ]))
        self.write(self.env.path("meter_resets.json"), json.dumps([
            "token",
            {"pool": "Claude week"},
            {"pool": "Claude week", "at": "soon"},
            {"pool": "Claude week", "at": "2026-10-17T12:00:00"},
            {"pool": "Claude week", "at": "2026-10-17T12:00:00Z"},
        ]))
        budget, err = self.run_quota()
        self.assertEqual([r["actual"] for r in budget], [80, 57])
        for index in range(4):
            self.assertIn("meter_resets.json entry %d" % index, err)
        self.assertNotIn("entry 4", err)

    def test_history_regressions_are_dropped_and_window_start_kept(self):
        os.makedirs(self.dash, exist_ok=True)
        plan = [
            self.budget_row("2026-10-16T08:00:00Z", 0, "Fri start", 0),
            self.budget_row("2026-10-17T07:00:00Z", 22),
            self.budget_row("2026-10-17T08:00:00Z", 0),
            self.budget_row("2026-10-17T09:00:00Z", 30),
            self.budget_row("2026-10-17T10:00:00Z", None, target=40),
            self.budget_row("2026-10-17T11:00:00Z", 0),
        ]
        self.write(self.env.path("budget.json"), json.dumps(plan))
        budget, err = self.run_quota()
        self.assertEqual(
            [r["when"] for r in budget],
            ["2026-10-16T08:00:00Z", "2026-10-17T07:00:00Z",
             "2026-10-17T09:00:00Z", "2026-10-17T10:00:00Z",
             "2026-10-17T15:00:00Z"],
        )
        self.assertEqual(budget[-1]["actual"], 57)

    def test_budget_plan_preserved_and_reading_inserted_in_order(self):
        os.makedirs(self.dash, exist_ok=True)
        plan = [
            {
                "when": "2026-10-17T07:00:00Z",
                "label": "Fri end",
                "target": None,
                "actual": 22,
            },
            {
                "when": "2026-10-18T07:00:00Z",
                "label": "Sat end",
                "target": 60,
                "actual": None,
            },
        ]
        self.write(self.env.path("budget.json"), json.dumps(plan))
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=io.StringIO(), env=self.env
        )
        with open(self.env.path("budget.json"), encoding="utf-8") as f:
            budget = json.load(f)
        self.assertEqual(len(budget), 3)
        self.assertEqual(budget[0]["when"], "2026-10-17T07:00:00Z")
        self.assertEqual(budget[0]["actual"], 22)
        self.assertEqual(budget[1]["when"], "2026-10-17T15:00:00Z")
        self.assertEqual(budget[1]["actual"], 57)
        self.assertEqual(budget[2]["when"], "2026-10-18T07:00:00Z")
        self.assertEqual(budget[2]["target"], 60)
        self.assertIsNone(budget[2]["actual"])

    def test_budget_repeat_reading_is_added_at_its_time(self):
        os.makedirs(self.dash, exist_ok=True)
        plan = [
            {
                "when": "2026-10-17T07:00:00Z",
                "label": "Fri end",
                "target": None,
                "actual": 22,
            },
            {
                "when": "2026-10-17T14:00:00Z",
                "label": "Sat 07:00",
                "target": None,
                "actual": 57,
            },
            {
                "when": "2026-10-18T07:00:00Z",
                "label": "Sat end",
                "target": 60,
                "actual": None,
            },
        ]
        self.write(self.env.path("budget.json"), json.dumps(plan))
        dashboard_lanes.main(
            ["quota"], stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=io.StringIO(), env=self.env
        )
        with open(self.env.path("budget.json"), encoding="utf-8") as f:
            budget = json.load(f)
        self.assertEqual(len(budget), 4)
        self.assertEqual(budget[:2], plan[:2])
        self.assertEqual(budget[2]["when"], "2026-10-17T15:00:00Z")
        self.assertEqual(budget[2]["actual"], 57)
        self.assertEqual(budget[3], plan[2])


class LoginMeterTest(QuotaCommandTest):
    """Each Claude login's panel is read under that login and written to
    the rows its pools name (russ, 2026-12-01, of spending from his second
    account: "Yes, proceed as planned."; row F1295)."""

    SECOND_PANEL = ("Current week (all models)\n"
                    "\u2588 2% used\n"
                    "Resets Oct 23, 11pm (America/Los_Angeles)\n")

    def setUp(self):
        super().setUp()
        path = os.path.join(os.path.dirname(self.dash), "pools.toml")
        with open(path, "w", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "Claude week"\nkind = "weekly"\n'
                    'meter = "claude_usage"\nreading = "Claude week"\n'
                    'config_dir = "~/.claude-2"\n\n'
                    '[[pool]]\nname = "Claude week 2"\nkind = "weekly"\n'
                    'meter = "claude_usage"\nreading = "Claude week 2"\n'
                    'panel = "Claude week"\nconfig_dir = "~/.claude"\n')
        self.env.environ.update(DCFS_POOLS=path, HOME="/home/u")
        self.logins = []
        self.second_fails = False
        every = self.env.runner

        def runner(cmd, **kwargs):
            if cmd[:3] != ["python3", "-I", "tools/agents/claude_usage.py"]:
                return every(cmd, **kwargs)
            self.assertEqual(cmd[3:], ["--cwd", self.main_repo])
            login = kwargs["env"].get("CLAUDE_CONFIG_DIR")
            self.logins.append(login)
            if login is None and self.second_fails:
                return subprocess.CompletedProcess(
                    cmd, 1, stderr="no panel", stdout="")
            return subprocess.CompletedProcess(
                cmd, 0, stderr="", stdout=self.claude_output
                if login == "/home/u/.claude-2" else self.SECOND_PANEL)

        self.env.runner = runner

    def rows(self, said=""):
        with unittest.mock.patch.dict(
                os.environ, {"CLAUDE_CONFIG_DIR": "/the/callers"}):
            out, err = io.StringIO(), io.StringIO()
            code = dashboard_lanes.main(
                ["quota"], stdin=io.StringIO(""), stdout=out, stderr=err,
                env=self.env)
        self.assertEqual((code, out.getvalue()), (0, ""))
        self.assertIn(said, err.getvalue())
        if not said:
            self.assertEqual(err.getvalue(), "")
        with open(self.env.path("quota.json"), encoding="utf-8") as f:
            return {row["pool"]: row["used_pct"] for row in json.load(f)}

    def test_each_login_is_read_into_its_own_row(self):
        self.assertEqual(self.rows(),
                         {"Claude week": 57, "Claude week 2": 2})

    def test_the_default_login_is_read_with_no_config_dir(self):
        """Naming ~/.claude would move the CLI's own .claude.json; and the
        caller's login is never the meter's."""
        self.rows()

        self.assertEqual(sorted(self.logins, key=str),
                         ["/home/u/.claude-2", None])

    def test_a_row_kept_from_the_last_read_survives_a_failed_one(self):
        self.rows()
        self.second_fails = True

        self.assertEqual(self.rows("exited 1: no panel"),
                         {"Claude week": 57, "Claude week 2": 2})


# LoginMeterTest takes QuotaCommandTest's fixture, not its tests.
for _name in dir(QuotaCommandTest):
    if _name.startswith("test_") and _name not in vars(LoginMeterTest):
        setattr(LoginMeterTest, _name, None)


class QuotaStopTest(Fixture):

    def setUp(self):
        super().setUp()
        self.current_time_str = "2026-10-17T15:00:00Z"
        self.env.now = lambda: self.current_time_str
        self.launched = []
        self.env.launcher = lambda cmd, **kwargs: (
            self.launched.append((cmd, kwargs))
        )

        def fake_runner(cmd, **kwargs):
            if cmd == ["python3", "-I", "tools/agents/claude_usage.py"]:
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=CLAUDE_USAGE_FIXTURE, stderr=""
                )
            elif cmd == ["agy", "-p", "/usage"]:
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=AGY_USAGE_FIXTURE, stderr=""
                )
            elif cmd == ["python3", "-I", "tools/agents/codex_meter.py",
                         "--json"]:
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=CODEX_USAGE_FIXTURE, stderr=""
                )
            elif cmd == ["python3", "-I", "tools/agents/opencode_go.py"]:
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=GO_USAGE_FIXTURE, stderr=""
                )
            elif cmd == ["python3", "-I", "tools/agents/cloudflare_meter.py"]:
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=CLOUDFLARE_USAGE_FIXTURE, stderr=""
                )
            elif cmd == ["python3", "-I", "tools/agents/ollama_meter.py"]:
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=OLLAMA_USAGE_FIXTURE, stderr=""
                )
            elif cmd == CONSOLE_CMD:
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=CONSOLE_USAGE_FIXTURE, stderr=""
                )
            elif cmd == GH_LIST:
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=json.dumps(CI_RUNS), stderr=""
                )
            raise AssertionError("unexpected command: %r" % cmd)

        self.env.runner = fake_runner

    def test_stop_launches_reader_when_read_at_missing_or_hourly(self):
        # Env runner should never be called by stop hook.
        self.env.runner = lambda *args, **kwargs: self.fail(
            "stop() must never call meters directly"
        )

        # 1. read_at is missing: stop() launches reader and writes read_at.
        out, _ = self.run_hook("stop", {"stop_hook_active": False})
        self.assertEqual(len(self.launched), 1)
        cmd, kwargs = self.launched[0]
        self.assertIn("quota", cmd)
        self.assertTrue(kwargs.get("start_new_session"))
        self.assertEqual(
            kwargs.get("env", {}).get("DCFS_DASHBOARD_DIR"), self.dash
        )
        read_at_path = self.env.path("quota.read_at")
        self.assertTrue(os.path.exists(read_at_path))
        with open(read_at_path, encoding="utf-8") as f:
            self.assertEqual(f.read().strip(), "2026-10-17T15:00:00Z")

        # 2. 30 minutes later: read_at is recent (< 1 hour), no launch.
        self.current_time_str = "2026-10-17T15:30:00Z"
        self.run_hook("stop", {"stop_hook_active": False})
        self.assertEqual(len(self.launched), 1)

        # 3. 61 minutes later: read_at is >= 1 hour old, launches reader.
        self.current_time_str = "2026-10-17T16:01:00Z"
        self.run_hook("stop", {"stop_hook_active": False})
        self.assertEqual(len(self.launched), 2)
        with open(read_at_path, encoding="utf-8") as f:
            self.assertEqual(f.read().strip(), "2026-10-17T16:01:00Z")


class LaneStateOverrideTest(Fixture):

    def run_cmd(self, argv):
        out, err = io.StringIO(), io.StringIO()
        code = dashboard_lanes.main(
            argv, stdin=io.StringIO(""), stdout=out, stderr=err, env=self.env
        )
        self.assertEqual(code, 0)
        return out.getvalue(), err.getvalue()

    def test_override_set_and_clear(self):
        # Set override with note
        out, err = self.run_cmd(
            ["lane-state", "lane-2", "paused", "quota"]
        )
        self.assertEqual((out, err), ("", ""))
        row = self.rows()["lane-2"]
        self.assertEqual(row["state"], "paused")
        self.assertEqual(row["agent"], "quota")
        self.assertEqual(row["step"], "main")

        # Clear override
        out, err = self.run_cmd(["lane-state", "lane-2", "clear"])
        self.assertEqual((out, err), ("", ""))
        row = self.rows()["lane-2"]
        self.assertEqual(row["state"], "idle")
        self.assertEqual(row["agent"], "")

    def test_override_auto_cleared_on_new_dispatch(self):
        self.run_cmd(["lane-state", "lane-2", "waiting", "review Sunday"])
        row = self.rows()["lane-2"]
        self.assertEqual(row["state"], "waiting")
        self.assertEqual(row["agent"], "review Sunday")

        # New agent dispatch into lane-2 automatically clears override
        self.launch(prompt="in ~/Sources/dircachefs-lanes/lane-2")
        row = self.rows()["lane-2"]
        self.assertEqual(row["state"], "running")
        self.assertEqual(row["agent"], "dcfs-implementer")

        states = dashboard_lanes.load_json(
            self.env.path("lane_states.json"), {}
        )
        self.assertNotIn("lane-2", states)


GH_LIST = ["gh", "run", "list", "--repo", "eatnumber1/dircachefs",
           "--limit", "12", "--json",
           "databaseId,headSha,conclusion,status,createdAt,workflowName,event"]

CI_RUNS = [
    {"databaseId": 901, "headSha": "abcdef0123456789", "conclusion": "success",
     "status": "completed", "createdAt": "2026-10-17T14:00:00Z",
     "workflowName": "CI", "event": "push"},
    {"databaseId": 902, "headSha": "1234567890abcdef", "conclusion": "",
     "status": "in_progress", "createdAt": "2026-10-17T14:30:00Z",
     "workflowName": "Presubmit", "event": "workflow_dispatch"},
]

EXPECTED_CI = [
    {"run": "901", "workflow": "CI", "commit": "abcdef01",
     "result": "success", "trigger": "push",
     "started": "2026-10-17T14:00:00Z"},
    {"run": "902", "workflow": "Presubmit", "commit": "12345678",
     "result": "in_progress", "trigger": "workflow_dispatch",
     "started": "2026-10-17T14:30:00Z"},
]


class CiRunsTest(Fixture):

    def setUp(self):
        super().setUp()
        self.env.now = lambda: "2026-10-17T15:00:00Z"
        self.gh = subprocess.CompletedProcess(
            GH_LIST, 0, stdout=json.dumps(CI_RUNS), stderr="")
        self.gh_calls = []
        self.launched = []
        self.env.launcher = lambda cmd, **kwargs: (
            self.launched.append((cmd, kwargs))
        )
        self.env.runner = self.fake_runner

    def fake_runner(self, cmd, **kwargs):
        if (cmd == GH_LIST
                or (len(cmd) >= 3 and cmd[:3] == ["gh", "run", "list"])):
            self.gh_calls.append((cmd, kwargs))
            return self.gh
        if cmd in (["python3", "-I", "tools/agents/claude_usage.py"],
                   ["agy", "-p", "/usage"],
                   ["python3", "-I", "tools/agents/codex_meter.py",
                    "--json"],
                   ["python3", "-I", "tools/agents/opencode_go.py"],
                   ["python3", "-I", "tools/agents/cloudflare_meter.py"],
                   ["python3", "-I", "tools/agents/ollama_meter.py"],
                   CONSOLE_CMD):
            return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
        raise AssertionError("unexpected command: %r" % cmd)

    def head(self):
        return subprocess.check_output(
            ["git", "rev-parse", "HEAD"], cwd=self.main_repo, text=True
        ).strip()

    def set_origin_main(self, sha):
        subprocess.check_call(
            ["git", "update-ref", "refs/remotes/origin/main", sha],
            cwd=self.main_repo)

    def write_read_sha(self, sha):
        os.makedirs(self.dash, exist_ok=True)
        self.write(self.env.path("ci.read_sha"), sha + "\n")

    def write_ci_json(self, runs):
        os.makedirs(self.dash, exist_ok=True)
        self.write(self.env.path("ci.json"), json.dumps(runs))

    def ci_launches(self):
        return [cmd for cmd, _ in self.launched if cmd[-1] == "ci"]

    def test_ci_passes_repo_slug_regardless_of_cwd(self):
        self.run_hook("ci", {})
        self.assertEqual(len(self.gh_calls), 1)
        cmd, _ = self.gh_calls[0]
        self.assertIn("--repo", cmd)
        repo_idx = cmd.index("--repo")
        self.assertEqual(cmd[repo_idx + 1], "eatnumber1/dircachefs")

        # In a lane clone where cwd is not the main checkout, gh argv still
        # targets the repository explicitly:
        self.env.main_repo = os.path.join(self.lanes, "lane-1")
        self.gh_calls.clear()
        self.run_hook("ci", {})
        self.assertEqual(len(self.gh_calls), 1)
        cmd2, _ = self.gh_calls[0]
        self.assertIn("--repo", cmd2)
        repo_idx2 = cmd2.index("--repo")
        self.assertEqual(cmd2[repo_idx2 + 1], "eatnumber1/dircachefs")

    def test_ci_command_writes_the_last_runs(self):
        self.run_hook("ci", {})
        with open(self.env.path("ci.json"), encoding="utf-8") as f:
            self.assertEqual(json.load(f), EXPECTED_CI)
        self.assertEqual(self.gh_calls[0][1]["cwd"], self.main_repo)

    def test_failing_gh_keeps_the_old_file_and_names_the_command(self):
        self.write_ci_json([])
        self.gh = subprocess.CompletedProcess(
            GH_LIST, 1, stdout="", stderr="no auth\n")
        _, err = self.run_hook("ci", {})
        with open(self.env.path("ci.json"), encoding="utf-8") as f:
            self.assertEqual(f.read(), "[]")
        self.assertEqual(len(err.splitlines()), 1)
        self.assertIn("gh run list", err)
        self.assertIn("no auth", err)

    def test_hourly_quota_reading_refreshes_ci_too(self):
        self.run_hook("quota", {})
        with open(self.env.path("ci.json"), encoding="utf-8") as f:
            self.assertEqual(json.load(f), EXPECTED_CI)

    def test_moved_origin_main_launches_a_ci_read(self):
        self.set_origin_main(self.head())
        self.write_read_sha("0" * 40)
        self.run_hook("stop", {"stop_hook_active": False})
        self.assertEqual(len(self.ci_launches()), 1)
        with open(self.env.path("ci.read_sha"), encoding="utf-8") as f:
            self.assertEqual(f.read().strip(), self.head())

    def test_unchanged_origin_main_with_finished_runs_launches_nothing(self):
        self.set_origin_main(self.head())
        self.write_read_sha(self.head())
        self.write_ci_json(EXPECTED_CI[:1])
        self.run_hook("stop", {"stop_hook_active": False})
        self.assertEqual(self.ci_launches(), [])

    def test_unfinished_run_launches_one_ci_read_per_stop(self):
        self.set_origin_main(self.head())
        self.write_read_sha(self.head())
        self.write_ci_json(EXPECTED_CI)
        self.run_hook("stop", {"stop_hook_active": False})
        self.assertEqual(len(self.ci_launches()), 1)
        self.run_hook("stop", {"stop_hook_active": False})
        self.assertEqual(len(self.ci_launches()), 2)

    def test_unfinished_run_without_origin_main_records_an_empty_sha(self):
        self.write_ci_json(EXPECTED_CI)
        self.run_hook("stop", {"stop_hook_active": False})
        self.assertEqual(len(self.ci_launches()), 1)
        with open(self.env.path("ci.read_sha"), encoding="utf-8") as f:
            self.assertEqual(f.read(), "\n")


class ClerkQueueTest(Fixture):

    def setUp(self):
        super().setUp()
        self.write(os.path.join(self.agents, "dcfs-mechanical.md"),
                   "---\nname: dcfs-mechanical\nmodel: haiku\neffort: low\n"
                   "---\nbody\n")

    def clerk(self, *args):
        out, err = io.StringIO(), io.StringIO()
        code = dashboard_lanes.main(
            ["clerk-queue"] + list(args), stdin=io.StringIO(""),
            stdout=out, stderr=err, env=self.env)
        self.assertEqual(code, 0)
        return out.getvalue(), err.getvalue()

    def stop(self):
        return self.run_hook("stop", {"stop_hook_active": False})[0]

    def settle(self):
        """Stop once so the dashboard is settled: stop asks nothing."""
        self.stop()

    def add_items(self, n):
        for i in range(n):
            self.clerk("add", "item %d" % i)

    def test_add_then_drain_numbers_items_in_order(self):
        self.assertEqual(self.clerk("add", "first", "item"), ("", ""))
        self.clerk("add", "second")
        self.clerk("add", "third\nsplit")
        out, err = self.clerk("drain")
        self.assertEqual(err, "")
        self.assertEqual(out.splitlines(), [
            "Bookkeeping clerk batch (orchestrator's queue):",
            "1. first item",
            "2. second",
            "3. third split",
            "Edit exactly the files named; commit on main in ~/Sources/"
            "dircachefs as 'plan: clerk batch: <short summary>' with your "
            "Co-Authored-By trailer; run bash .github/ci/commit_subjects.sh "
            "origin/main..main; report the hash and gate status.",
        ])

    def test_drain_empties_the_queue(self):
        self.clerk("add", "one")
        self.clerk("drain")
        self.assertEqual(self.clerk("drain"), ("", ""))
        self.assertFalse(os.path.exists(self.env.path("clerk_queue.md")))

    def test_drain_keeps_the_brief_it_printed(self):
        # The queue is emptied by the drain: a caller that loses the output
        # (a truncated tool result) must be able to read the brief again.
        self.clerk("add", "one")
        self.clerk("add", "two " * 400)
        out, _ = self.clerk("drain")
        with open(self.env.path("clerk_brief.last.md")) as f:
            self.assertEqual(f.read(), out)
        self.assertEqual(self.clerk("drain"), ("", ""))
        with open(self.env.path("clerk_brief.last.md")) as f:
            self.assertEqual(f.read(), out)

    def test_an_item_with_any_line_break_stays_one_item(self):
        self.clerk("add", "a\rb\u2028c\x0bd")
        self.clerk("add", "next")
        self.assertEqual(len(dashboard_lanes.clerk_items(self.env)), 2)

    def test_drain_of_an_empty_queue_prints_nothing(self):
        self.assertEqual(self.clerk("drain"), ("", ""))
        self.assertFalse(
            os.path.exists(self.env.path("clerk_queue.dispatched")))

    def test_add_without_text_is_a_usage_error(self):
        out, err = self.clerk("add")
        self.assertEqual(out, "")
        self.assertEqual(len(err.splitlines()), 1)
        self.assertIn("usage", err)
        self.assertFalse(os.path.exists(self.env.path("clerk_queue.md")))

    def test_add_rejects_flags(self):
        for args in (["--help"], ["ok", "-x"]):
            with self.subTest(args=args):
                out, err = self.clerk("add", *args)
                self.assertEqual(out, "")
                self.assertIn("usage: clerk-queue add TEXT...", err)
                self.assertEqual(len(err.splitlines()), 1)
                self.assertFalse(
                    os.path.exists(self.env.path("clerk_queue.md")))

    def test_bare_and_unknown_subcommands_are_errors(self):
        for args in ([], ["bogus"]):
            out, err = self.clerk(*args)
            self.assertEqual(out, "")
            self.assertEqual(len(err.splitlines()), 1)

    def test_stop_nags_when_queue_is_non_empty_and_no_agent_runs(self):
        self.settle()
        self.clerk("add", "one")
        nag = json.loads(self.run_hook(
            "stop", {"stop_hook_active": False})[0])
        self.assertNotIn("decision", nag)
        self.assertEqual(
            nag["systemMessage"],
            "Clerk queue has 1 items: run `dashboard_lanes.py clerk-queue "
            "drain` and dispatch one dcfs-mechanical clerk (effort low) with "
            "its output.")

    def test_stop_does_not_ask_with_an_agent_running_and_fewer_items(self):
        self.settle()
        self.launch(prompt="none")
        self.add_items(4)
        self.assertEqual(self.stop(), "")

    def test_stop_nags_at_five_items_with_an_agent_running(self):
        self.settle()
        self.launch(prompt="none")
        self.add_items(5)
        message = json.loads(self.run_hook(
            "stop", {"stop_hook_active": False})[0])["systemMessage"]
        self.assertTrue(
            message.startswith("Clerk queue has 5 items: "), message)

    def test_stop_hook_active_stays_quiet(self):
        self.settle()
        self.clerk("add", "one")
        self.assertEqual(self.run_hook(
            "stop", {"stop_hook_active": True})[0], "")

    def post_context(self):
        out, _ = self.launch(agent_id="a9", prompt="none")
        return json.loads(out)["hookSpecificOutput"]["additionalContext"]

    def test_post_tool_use_carries_the_queue_reminder_at_five(self):
        self.settle()
        self.add_items(5)
        context = self.post_context()
        self.assertIn("Clerk queue has 5 items: ", context)

    def test_post_tool_use_is_quiet_below_five_items(self):
        self.settle()
        self.add_items(4)
        out, _ = self.launch(agent_id="a9", prompt="none")
        self.assertEqual(out, "")

    def test_stop_never_blocks_for_the_clerk_queue(self):
        self.settle()
        self.add_items(7)
        out = self.run_hook("stop", {"stop_hook_active": False})[0]
        self.assertNotIn("decision", json.loads(out))
        self.assertNotIn("reason", json.loads(out))

    def test_stop_nag_names_only_the_clerk_ask(self):
        self.settle()
        self.clerk("add", "one")
        self.run_cmd_lane_state()
        message = json.loads(self.run_hook(
            "stop", {"stop_hook_active": False})[0])["systemMessage"]
        self.assertNotIn("lanes.json", message)
        self.assertTrue(
            message.startswith("Clerk queue has 1 items: "), message)

    def run_cmd_lane_state(self):
        dashboard_lanes.main(
            ["lane-state", "lane-2", "paused", "clerk test"],
            stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=io.StringIO(), env=self.env)

    def test_no_clerk_ask_while_the_drain_marker_exists(self):
        self.settle()
        self.clerk("add", "one")
        self.clerk("drain")
        self.clerk("add", "two")
        self.assertEqual(self.stop(), "")

    def test_mechanical_stop_clears_the_drain_marker(self):
        self.clerk("add", "one")
        self.clerk("drain")
        self.launch(subagent_type="dcfs-mechanical", prompt="none")
        self.assertTrue(
            os.path.exists(self.env.path("clerk_queue.dispatched")))
        self.run_hook("subagent-stop", {"agent_id": "a1"})
        self.assertFalse(
            os.path.exists(self.env.path("clerk_queue.dispatched")))

    def test_other_stops_leave_the_drain_marker(self):
        self.clerk("add", "one")
        self.clerk("drain")
        self.launch(prompt="none")
        self.run_hook("subagent-stop", {"agent_id": "a1"})
        self.assertTrue(
            os.path.exists(self.env.path("clerk_queue.dispatched")))

    def test_mechanical_stop_without_a_marker_is_quiet(self):
        self.launch(subagent_type="dcfs-mechanical", prompt="none")
        self.assertEqual(
            self.run_hook("subagent-stop", {"agent_id": "a1"}), ("", ""))


NOW = "2026-10-23T09:00:00Z"
CLERK_SKILL = ".claude/skills/dcfs-clerk-batch/SKILL.md"


class MechanizeNudgeTest(Fixture):
    """The Stop hook's nudge on a chore done by hand a second time a day."""

    def setUp(self):
        super().setUp()
        self.env.now = NOW
        self.write(os.path.join(self.agents, "dcfs-mechanical.md"),
                   "---\nname: dcfs-mechanical\nmodel: haiku\neffort: low\n"
                   "---\nbody\n")

    def ledger(self, *task_classes, day="2026-10-23"):
        path = self.env.ledger_path()
        os.makedirs(os.path.dirname(path), exist_ok=True)
        rows = dashboard_lanes.read_ledger(path)
        for task_class in task_classes:
            row = {col: "" for col in dashboard_lanes.LEDGER_COLUMNS}
            row.update({"id": "r%d" % len(rows),
                        "dispatched": day + "T08:00:00Z",
                        "task_class": task_class})
            rows.append(row)
        dashboard_lanes.write_ledger(path, rows)

    def stop(self):
        return self.run_hook("stop", {"stop_hook_active": False})[0]

    def message(self):
        out = self.stop()
        return json.loads(out)["systemMessage"] if out else ""

    def test_second_clerk_run_in_a_day_without_a_skill_nudges(self):
        self.ledger("clerk", "clerk")
        self.assertEqual(self.message(),
                         "second manual clerk today: mechanize it")

    def test_one_run_is_quiet(self):
        self.ledger("clerk")
        self.assertEqual(self.stop(), "")

    def test_runs_on_different_days_are_quiet(self):
        self.ledger("clerk", day="2026-10-22")
        self.ledger("clerk")
        self.assertEqual(self.stop(), "")

    def test_the_nudge_comes_once_a_day(self):
        self.ledger("clerk", "clerk", "clerk")
        self.assertNotEqual(self.stop(), "")
        self.assertEqual(self.run_hook(
            "stop", {"stop_hook_active": False})[0], "")

    def test_the_nudge_comes_again_the_next_day(self):
        self.ledger("clerk", "clerk")
        self.assertNotEqual(self.stop(), "")
        self.env.now = "2026-10-24T09:00:00Z"
        self.ledger("clerk", "clerk", day="2026-10-24")
        self.assertNotEqual(self.run_hook(
            "stop", {"stop_hook_active": False})[0], "")

    def test_a_skill_for_the_class_silences_it(self):
        self.commit_file(CLERK_SKILL, "---\nname: dcfs-clerk-batch\n---\n")
        self.ledger("clerk", "clerk")
        self.assertEqual(self.stop(), "")

    def test_a_class_that_is_judgement_work_is_not_a_chore(self):
        self.ledger("implementation", "implementation", "review", "review")
        self.assertEqual(self.stop(), "")

    def test_each_chore_without_a_mechanism_nudges_by_its_class(self):
        for task_class in ("merge", "lane-setup", "quota"):
            with self.subTest(task_class=task_class):
                self.ledger(task_class, task_class)
        out = json.loads(self.stop())["systemMessage"]
        self.assertEqual(
            "second manual merge today: mechanize it second manual "
            "lane-setup today: mechanize it second manual quota today: "
            "mechanize it", out)

    def test_a_script_for_a_class_silences_it(self):
        self.commit_file("tools/agents/merge_lane.py", "# merge\n")
        self.ledger("merge", "merge")
        self.assertEqual(self.stop(), "")

    def test_the_nudge_rides_with_the_clerk_ask(self):
        self.ledger("clerk", "clerk")
        dashboard_lanes.main(
            ["clerk-queue", "add", "one"], stdin=io.StringIO(""),
            stdout=io.StringIO(), stderr=io.StringIO(), env=self.env)
        message = json.loads(self.run_hook(
            "stop", {"stop_hook_active": False})[0])["systemMessage"]
        self.assertTrue(message.startswith("Clerk queue has 1 items: "))
        self.assertTrue(
            message.endswith("second manual clerk today: mechanize it"))

    def test_a_subagent_stop_does_not_nudge(self):
        self.ledger("clerk", "clerk")
        self.assertEqual(self.run_hook(
            "stop", {"agent_id": "a1"})[0], "")


class ChoreClassTest(Fixture):

    def setUp(self):
        super().setUp()
        self.write(os.path.join(self.agents, "dcfs-mechanical.md"),
                   "---\nname: dcfs-mechanical\nmodel: haiku\neffort: low\n"
                   "---\nbody\n")

    def recorded_class(self, prompt):
        self.launch(subagent_type="dcfs-mechanical", prompt=prompt)
        rows = dashboard_lanes.read_ledger(self.env.ledger_path())
        return rows[-1]["task_class"]

    def test_a_drained_clerk_brief_is_the_clerk_class(self):
        self.assertEqual(
            self.recorded_class(
                "Bookkeeping clerk batch (orchestrator's queue):\n1. x\n"),
            "clerk")

    def test_any_other_mechanical_dispatch_stays_mechanical(self):
        self.assertEqual(self.recorded_class("rename a thing"), "mechanical")


PHASE_FILE = """# Phase 4 - Pinned host tools

## 4.15 Licence correctness for everything we use (russ, 2026-10-16)

### 4.15 as built (a sub-section, not a step)

## 25.48 Foreman single mode (russ, 2026-10-19; done, fa037f4a..1565b72d)

## 25.47 Procedures as skills (russ, 2026-10-18; queued, not started)

## 25.83 test_first judges Starlark (S1 done 2026-10-22; S2 and S3 queued)

## 25.3 CI triage of run 38030966315 (merged 2026-10-10, 010ba9a)

## 7.3 Warnings (parked late)

## 7.4 Lint (dropped, superseded by 7.5)

## 12.6-12.10 Ideas borrowed from prior art (queued)

## 4.15 Licence correctness again (done)
"""
README = """# Plan

| # | Phase | Status |
|---|-------|--------|
| 3 | [Drop the kernel patch](phases/03-x.md) | done 2026-10-05, c904672 (patch removed) |
| 4 | [Pinned host tools](phases/04-x.md) | in progress (4.15 parked) |
"""


class PlanCensusTest(Fixture):

    def census(self, phase=PHASE_FILE, log="", readme=README):
        plan = os.path.join(self.main_repo, "docs", "plan")
        os.makedirs(os.path.join(plan, "phases"), exist_ok=True)
        self.write(os.path.join(plan, "phases", "04-x.md"), phase)
        self.write(os.path.join(plan, "README.md"), readme)
        self.write(os.path.join(plan, "log.md"), log)
        out, err = io.StringIO(), io.StringIO()
        dashboard_lanes.main(
            ["plan"], stdin=io.StringIO(""), stdout=out, stderr=err,
            env=self.env)
        self.assertEqual((out.getvalue(), err.getvalue()), ("", ""))
        with open(self.env.path("plan.json"), encoding="utf-8") as f:
            return {r["step"]: r for r in json.load(f)}

    def test_a_phase_row_comes_from_the_readme_table(self):
        rows = self.census()

        self.assertEqual(rows["3"], {
            "step": "3", "phase": 3, "title": "Drop the kernel patch",
            "state": "done", "evidence": "c904672"})
        self.assertEqual(rows["4"]["state"], "in_progress")
        self.assertEqual(rows["4"]["evidence"], "docs/plan/README.md:6")

    def test_a_phase_state_ignores_what_its_parenthesis_says_of_steps(self):
        rows = self.census()

        self.assertEqual(rows["4"]["state"], "in_progress")

    def test_a_step_row_has_step_phase_title_state_and_evidence(self):
        rows = self.census()

        self.assertEqual(rows["25.48"], {
            "step": "25.48", "phase": 25, "title": "Foreman single mode",
            "state": "done", "evidence": "fa037f4a..1565b72d"})

    def test_a_step_with_no_status_is_open_and_cites_its_heading(self):
        rows = self.census()

        self.assertEqual(rows["4.15"]["state"], "open")
        self.assertEqual(rows["4.15"]["evidence"],
                         "docs/plan/phases/04-x.md:3")

    def test_the_first_heading_of_a_step_wins_and_subsections_are_no_step(
            self):
        rows = self.census()

        self.assertEqual(rows["4.15"]["title"],
                         "Licence correctness for everything we use")

    def test_states_follow_the_headings_status_words(self):
        rows = self.census()

        self.assertEqual(
            {step: rows[step]["state"] for step in
             ("25.47", "25.83", "25.3", "7.3", "7.4", "12.6-12.10")},
            {"25.47": "queued", "25.83": "in_progress", "25.3": "done",
             "7.3": "parked", "7.4": "dropped", "12.6-12.10": "queued"})

    def test_a_number_is_not_a_hash(self):
        rows = self.census()

        self.assertEqual(rows["25.3"]["evidence"], "010ba9a")

    def test_the_log_marks_a_queued_step_merged_with_its_hash(self):
        rows = self.census(log=(
            "- 2026-10-20: 25.47 skills merged 0123abc4 on main\n"))

        self.assertEqual(rows["25.47"]["state"], "done")
        self.assertEqual(rows["25.47"]["evidence"], "0123abc4")

    def test_the_latest_log_line_wins(self):
        rows = self.census(log=(
            "- 25.47 merged 1111aaa1\n- 25.47 merged 2222bbb2\n"))

        self.assertEqual(rows["25.47"]["evidence"], "2222bbb2")

    def test_a_merged_slice_does_not_finish_its_step(self):
        rows = self.census(log=(
            "- 25.47a merged 0123abc4\n"
            "- 25.47 slices a and b merged 4567def8\n"))

        self.assertEqual(rows["25.47"]["state"], "queued")

    def test_the_log_does_not_reopen_a_step_the_heading_calls_done(self):
        rows = self.census(log="- 25.48 queued again\n")

        self.assertEqual(rows["25.48"]["state"], "done")

    def test_stop_regenerates_the_census_when_main_moves(self):
        self.commit_file("docs/plan/README.md", README)
        self.commit_file("docs/plan/log.md", "")
        self.commit_file("docs/plan/phases/04-x.md", PHASE_FILE)
        self.run_hook("stop", {"stop_hook_active": False})
        self.assertIn("25.47", self.plan_steps())

        self.write(self.env.path("plan.json"), "[]\n")
        self.run_hook("stop", {"stop_hook_active": False})
        self.assertEqual(self.plan_steps(), set())

        self.commit_file("docs/plan/phases/05-y.md", "## 5.1 Next (queued)\n")
        self.run_hook("stop", {"stop_hook_active": False})
        self.assertIn("5.1", self.plan_steps())

    def plan_steps(self):
        with open(self.env.path("plan.json"), encoding="utf-8") as f:
            return {r["step"] for r in json.load(f)}

    def test_a_plan_with_no_readme_is_reported_and_stop_goes_on(self):
        self.commit_file("docs/plan/phases/04-x.md", PHASE_FILE)

        _, err = self.run_hook("stop", {"stop_hook_active": False})

        self.assertIn("plan census", err)
        self.assertIn("README.md", err)
        self.assertFalse(os.path.exists(self.env.path("plan.json")))
        self.assertTrue(os.path.exists(self.env.path("sloc.json")))

    def test_a_checkout_with_no_plan_gets_no_plan_file(self):
        self.run_hook("stop", {"stop_hook_active": False})

        self.assertFalse(os.path.exists(self.env.path("plan.json")))


SESSION = "abcd1234-ef56-4789-a012-3456789abcde"


def assistant(msg_id, when, model="claude-opus-5-5", **usage):
    """One transcript line: an assistant message and its usage block."""
    return json.dumps({
        "type": "assistant", "timestamp": when, "sessionId": SESSION,
        "message": {"id": msg_id, "model": model, "usage": usage}})


def tokens(input_tokens=0, output_tokens=0, cache_read=0, cache_creation=0):
    return dict(input_tokens=input_tokens, output_tokens=output_tokens,
                cache_read_input_tokens=cache_read,
                cache_creation_input_tokens=cache_creation)


class OrchestratorSessionTest(Fixture):
    """The orchestrator's own Claude session is logged in the ledger.

    The ledger had no row for it, so the meter's weekly percent was shared
    among the work that was logged. A real orchestrator transcript is over
    100 MB and takes 19 s to read on this machine, longer than the Stop
    hook may run (10 s), so the hook only hands the transcript to a detached
    reader, which reads what was appended since it last looked and keeps a
    row per session and UTC day.
    """

    DAY1 = "orch-abcd1234-20261023"
    DAY2 = "orch-abcd1234-20261024"

    def setUp(self):
        super().setUp()
        self.transcript = os.path.join(self.dash, "session.jsonl")
        os.makedirs(self.dash)
        self.launched = []
        self.env.launcher = lambda cmd, **kwargs: self.launched.append(cmd)
        self.save(
            # msg_1 is written twice, as streaming does, and counts once.
            assistant("msg_1", "2026-10-23T10:00:00.250Z",
                      **tokens(10, 1, 1000, 100)),
            assistant("msg_1", "2026-10-23T10:00:01.500Z",
                      **tokens(10, 20, 1000, 100)),
            json.dumps({"type": "user", "timestamp": "2026-10-23T10:05:00Z",
                        "message": {"content": "hi"}}),
            assistant("msg_2", "2026-10-23T23:59:00Z",
                      **tokens(5, 15, 2000)),
            assistant("msg_3", "2026-10-24T00:01:00Z",
                      model="claude-sonnet-5-5", **tokens(1, 2, 300)),
            assistant("msg_4", "2026-10-24T00:02:00Z", model="<synthetic>",
                      **tokens()))

    def save(self, *lines):
        self.write(self.transcript, "\n".join(lines) + "\n")

    def append(self, *lines, end="\n"):
        with open(self.transcript, "a", encoding="utf-8") as f:
            f.write("\n".join(lines) + end)

    def stop(self, **fields):
        event = {"stop_hook_active": False, "session_id": SESSION,
                 "transcript_path": self.transcript, "cwd": self.main_repo}
        event.update(fields)
        return self.run_hook("stop", event)

    def read(self, session=SESSION, path=None):
        """Runs the detached reader's command, as the hook launches it."""
        return self.run_cmd(["orchestrator-session", session,
                             path or self.transcript])

    def run_cmd(self, argv):
        out, err = io.StringIO(), io.StringIO()
        code = dashboard_lanes.main(
            argv, stdin=io.StringIO(""), stdout=out, stderr=err,
            env=self.env)
        self.assertEqual(code, 0)
        return out.getvalue(), err.getvalue()

    def readers(self):
        """The commands the Stop hook launched to read a transcript."""
        return [c for c in self.launched if "orchestrator-session" in c]

    def rows(self):
        return {r["id"]: r for r in
                dashboard_lanes.read_ledger(self.env.ledger_path())}

    def test_a_stop_launches_the_reader_with_the_session_and_transcript(self):
        out, err = self.stop()
        self.assertEqual((out, err), ("", ""))
        (cmd,) = self.readers()
        self.assertEqual(cmd[-3:], ["orchestrator-session", SESSION,
                                    self.transcript])
        self.assertEqual(cmd[:2], [sys.executable, "-I"])

    def test_the_stop_hook_itself_does_not_read_the_transcript(self):
        os.remove(self.transcript)
        out, err = self.stop()
        self.assertEqual(err, "")
        self.assertEqual(len(self.readers()), 1)
        self.assertEqual(self.rows(), {})

    def test_that_test_does_not_depend_on_where_tmpdir_is(self):
        # A worker's TMPDIR is inside its lane, and a stop whose cwd is in a
        # lane launches no reader (F238): the test above must pass there too.
        lane_tmp = os.path.join(self.dash, "dircachefs", "lanes", "lane-3")
        os.makedirs(lane_tmp)
        with mock.patch.dict(os.environ, {"TMPDIR": lane_tmp}), \
                mock.patch.object(tempfile, "tempdir", None):
            self.setUp()
            getattr(self, "test_a_stop_launches_the_reader_with_the_"
                          "session_and_transcript")()

    def test_a_subagents_stop_launches_nothing(self):
        self.stop(agent_id="a1")
        self.assertEqual(self.readers(), [])

    def test_a_stop_that_continues_the_session_launches_nothing(self):
        self.stop(stop_hook_active=True)
        self.assertEqual(self.readers(), [])

    def test_a_session_in_a_lane_is_foremans_to_log_not_this_hooks(self):
        self.stop(cwd=os.path.join(self.lanes, "lane-1"))
        self.stop(cwd="/home/someone/Sources/dircachefs/lanes/lane-3")
        self.assertEqual(self.readers(), [])

    def test_an_event_without_a_session_or_a_transcript_launches_nothing(self):
        self.run_hook("stop", {"stop_hook_active": False})
        self.stop(session_id="")
        self.stop(transcript_path=None)
        self.assertEqual(self.readers(), [])

    def test_the_reader_logs_a_row_for_each_day_of_the_session(self):
        out, err = self.read()
        self.assertEqual((out, err), ("", ""))
        self.assertEqual(sorted(self.rows()), [self.DAY1, self.DAY2])

    def test_a_days_row_sums_its_messages_once_each(self):
        self.read()
        row = self.rows()[self.DAY1]
        self.assertEqual(row["input_tokens"], "15")
        self.assertEqual(row["output_tokens"], "35")
        self.assertEqual(row["cache_read_tokens"], "3000")
        self.assertEqual(row["cache_creation_tokens"], "100")
        self.assertEqual(row["tokens"], str(15 + 35 + 3000 + 100))

    def test_the_row_names_the_session_the_model_and_when_it_began(self):
        self.read()
        row = self.rows()[self.DAY1]
        self.assertEqual(
            (row["agent"], row["task_class"], row["step"], row["model"]),
            ("orchestrator", "orchestrator", "orchestrator",
             "claude-opus-5-5"))
        self.assertEqual(row["dispatched"], "2026-10-23T10:00:00Z")
        self.assertEqual(row["duration_s"], str(13 * 3600 + 59 * 60))
        self.assertIn("session=" + SESSION, row["notes"])
        self.assertIn("day=2026-10-23", row["notes"])

    def test_a_message_belongs_to_the_utc_day_of_its_timestamp(self):
        self.read()
        row = self.rows()[self.DAY2]
        self.assertEqual(row["tokens"], "303")
        self.assertEqual(row["model"], "claude-sonnet-5-5")
        self.assertEqual(row["dispatched"], "2026-10-24T00:01:00Z")

    def test_the_next_read_adds_what_was_appended_to_the_row(self):
        self.read()
        self.append(assistant("msg_5", "2026-10-24T01:00:00Z",
                              model="claude-sonnet-5-5", **tokens(7)))
        self.read()
        rows = self.rows()
        self.assertEqual(len(rows), 2)
        self.assertEqual(rows[self.DAY2]["tokens"], "310")
        self.assertEqual(rows[self.DAY1]["tokens"], "3150")

    def test_a_read_with_nothing_new_leaves_the_ledger_file_alone(self):
        self.read()
        path = self.env.ledger_path()
        before = os.stat(path).st_mtime_ns
        with open(path, encoding="utf-8") as f:
            text = f.read()
        self.read()
        with open(path, encoding="utf-8") as f:
            self.assertEqual(f.read(), text)
        self.assertEqual(os.stat(path).st_mtime_ns, before)

    def test_a_read_goes_on_from_where_the_last_one_stopped(self):
        self.read()
        # Blank out what was read, keeping its length, and append: only the
        # new message can be counted, and the old sums must still stand.
        with open(self.transcript, "rb") as f:
            old = f.read()
        self.write(self.transcript, "\n" * len(old))
        self.append(assistant("msg_5", "2026-10-23T12:00:00Z", **tokens(7)))
        self.read()
        self.assertEqual(self.rows()[self.DAY1]["tokens"], str(3150 + 7))

    def test_a_transcript_that_shrank_is_read_afresh(self):
        self.read()
        self.save(assistant("msg_9", "2026-10-25T09:00:00Z", **tokens(4)))
        self.read()
        rows = self.rows()
        self.assertEqual(rows["orch-abcd1234-20261025"]["tokens"], "4")
        # The days already logged stay as they were.
        self.assertEqual(rows[self.DAY1]["tokens"], "3150")

    def test_a_line_not_yet_finished_is_left_for_the_next_read(self):
        self.read()
        whole = assistant("msg_6", "2026-10-24T02:00:00Z",
                          model="claude-sonnet-5-5", **tokens(9))
        self.append(whole[:30], end="")
        out, err = self.read()
        self.assertEqual((out, err), ("", ""))
        self.assertEqual(self.rows()[self.DAY2]["tokens"], "303")
        self.append(whole[30:])
        self.read()
        self.assertEqual(self.rows()[self.DAY2]["tokens"], "312")

    def test_a_message_written_across_two_reads_counts_once_by_its_last(self):
        self.read()
        self.append(assistant("msg_7", "2026-10-24T03:00:00Z",
                              model="claude-sonnet-5-5", **tokens(1, 2)))
        self.read()
        self.append(assistant("msg_7", "2026-10-24T03:00:02Z",
                              model="claude-sonnet-5-5", **tokens(1, 50)))
        self.read()
        # 303 before, and msg_7 is 1 + 50, not 3 + 51.
        self.assertEqual(self.rows()[self.DAY2]["tokens"], str(303 + 51))

    def test_lines_without_usage_between_two_reads_of_a_message_keep_it(self):
        self.read()
        self.append(assistant("msg_7", "2026-10-24T03:00:00Z",
                              model="claude-sonnet-5-5", **tokens(1, 2)))
        self.read()
        self.append(json.dumps({"type": "user",
                                "timestamp": "2026-10-24T03:00:01Z",
                                "message": {"content": "hi"}}))
        self.read()
        self.append(assistant("msg_7", "2026-10-24T03:00:02Z",
                              model="claude-sonnet-5-5", **tokens(1, 50)))
        self.read()
        self.assertEqual(self.rows()[self.DAY2]["tokens"], str(303 + 51))

    def test_a_read_of_lines_without_usage_leaves_the_ledger_unlocked(self):
        self.read()
        self.append(json.dumps({"type": "user",
                                "timestamp": "2026-10-24T03:00:01Z",
                                "message": {"content": "hi"}}))
        with mock.patch.object(dashboard_lanes,
                               "upsert_ledger_rows") as upsert:
            self.read()
        upsert.assert_not_called()
        with open(self.env.path("orchestrator_sessions.json"),
                  encoding="utf-8") as f:
            self.assertEqual(json.load(f)[SESSION]["offset"],
                             os.path.getsize(self.transcript))

    def test_two_sessions_have_rows_of_their_own(self):
        other = os.path.join(self.dash, "other.jsonl")
        self.write(other, assistant("m1", "2026-10-23T11:00:00Z",
                                    **tokens(8)) + "\n")
        self.read()
        self.read(session="ffff0000-aaaa", path=other)
        rows = self.rows()
        self.assertEqual(rows["orch-ffff0000-20261023"]["tokens"], "8")
        self.assertEqual(rows[self.DAY1]["tokens"], "3150")

    def test_other_rows_of_the_ledger_and_a_hand_made_verdict_are_kept(self):
        self.run_hook("post-agent", {
            "tool_input": {"subagent_type": "dcfs-implementer",
                           "prompt": "in ~/Sources/dircachefs-lanes/lane-2",
                           "description": "do thing"},
            "tool_response": {"agentId": "a1", "status": "async_launched"},
        })
        self.read()
        self.run_cmd(["ledger", "set", self.DAY1, "verdict=checked"])
        self.append(assistant("msg_8", "2026-10-23T12:00:00Z", **tokens(1)))
        self.read()
        rows = self.rows()
        self.assertEqual(len(rows), 3)
        self.assertEqual(rows["a1"]["agent"], "dcfs-implementer")
        self.assertEqual(rows[self.DAY1]["verdict"], "checked")
        self.assertEqual(rows[self.DAY1]["tokens"], "3151")

    def test_the_reads_position_is_kept_in_the_dashboard_directory(self):
        self.read()
        with open(self.env.path("orchestrator_sessions.json"),
                  encoding="utf-8") as f:
            state = json.load(f)
        self.assertEqual(state[SESSION]["offset"],
                         os.path.getsize(self.transcript))

    def test_an_unreadable_transcript_is_one_line_and_logs_nothing(self):
        os.remove(self.transcript)
        out, err = self.read()
        self.assertEqual(len(err.splitlines()), 1)
        self.assertIn("unreadable", err)
        self.assertEqual(self.rows(), {})

    def test_a_transcript_with_no_usage_logs_nothing(self):
        self.save(json.dumps({"type": "user", "timestamp":
                              "2026-10-23T10:05:00Z"}))
        self.read()
        self.assertEqual(self.rows(), {})

    def test_a_line_that_is_not_json_is_skipped_and_said(self):
        self.append("{oops", "[1]")
        out, err = self.read()
        self.assertEqual(len(err.splitlines()), 1)
        self.assertIn("2 lines", err)
        self.assertEqual(self.rows()[self.DAY1]["tokens"], "3150")

    def test_a_message_without_a_timestamp_has_no_day_and_is_left_out(self):
        self.save(assistant("m", "2026-10-23T10:00:00Z", **tokens(4)),
                  json.dumps({"type": "assistant", "message": {
                      "id": "n", "model": "claude-opus-5-5",
                      "usage": {"input_tokens": 99}}}))
        self.read()
        self.assertEqual(self.rows()[self.DAY1]["tokens"], "4")

    def test_a_timestamp_with_no_offset_is_utc(self):
        self.save(assistant("m", "2026-10-23T10:00:00", **tokens(4)))
        self.read()
        self.assertEqual(self.rows()[self.DAY1]["dispatched"],
                         "2026-10-23T10:00:00Z")

    def test_a_timestamp_that_is_not_a_time_is_one_line_and_logs_nothing(self):
        self.save(assistant("m", "yesterday", **tokens(4)))
        out, err = self.read()
        self.assertEqual(len(err.splitlines()), 1)
        self.assertEqual(self.rows(), {})

    def test_the_command_needs_a_session_and_a_transcript(self):
        out, err = self.run_cmd(["orchestrator-session", SESSION])
        self.assertEqual(out, "")
        self.assertIn("usage: orchestrator-session", err)


class FNumberTest(Fixture):

    def setUp(self):
        super().setUp()
        # The fixture's lanes have a .git naming a git directory that is not
        # one; here a lane with a .git is a real clone or a failure.
        for n in (1, 2):
            shutil.rmtree(os.path.join(self.lanes, "lane-%d" % n))

    def f_number(self, *args):
        out, err = io.StringIO(), io.StringIO()
        code = dashboard_lanes.main(
            ["f-number"] + list(args), stdin=io.StringIO(""),
            stdout=out, stderr=err, env=self.env)
        self.assertEqual(code, 0)
        return out.getvalue(), err.getvalue()

    def followups(self, *ids):
        """main gets one file per row under docs/plan/followups/ (F853)."""
        for i in ids:
            self.commit_file("docs/plan/followups/%s.tsv" % i,
                             "%s\t2026-10-23\tx\ty\tz\topen\n" % i)

    def queued(self):
        path = self.env.path("clerk_queue.md")
        if not os.path.exists(path):
            return []
        with open(path, encoding="utf-8") as f:
            return f.read().splitlines()

    def test_allocates_the_next_after_the_files_maximum(self):
        self.followups("F2", "F10", "F9")
        self.assertEqual(self.f_number("allocate", "do", "it"),
                         ("F11\n", ""))

    def test_a_higher_number_in_a_queued_item_wins(self):
        self.followups("F2")
        self.write_queue(["note about F40 and F7"])
        self.assertEqual(self.f_number("allocate", "x")[0], "F41\n")

    def write_queue(self, items):
        os.makedirs(self.dash, exist_ok=True)
        self.write(self.env.path("clerk_queue.md"),
                   "".join(i + "\n" for i in items))

    def test_a_step_branch_wins(self):
        self.followups("F2")
        subprocess.check_call(["git", "branch", "step-F300-thing"],
                              cwd=self.main_repo)
        self.assertEqual(self.f_number("allocate", "x")[0], "F301\n")

    def test_two_allocations_in_a_row_differ(self):
        self.followups("F2")
        a = self.f_number("allocate", "one")[0]
        b = self.f_number("allocate", "two")[0]
        self.assertEqual((a, b), ("F3\n", "F4\n"))

    def test_two_concurrent_processes_never_share_a_number(self):
        self.followups("F2")
        script = (
            "import sys, dashboard_lanes as d\n"
            "env = d.Env(dashboard_dir=sys.argv[1], lanes_root='/nonexistent',"
            " agents_dir='/nonexistent', proc_root='/nonexistent',"
            " main_repo=sys.argv[2])\n"
            "d.main(['f-number', 'allocate', 'x'], env=env)\n")
        procs = [subprocess.Popen(
            [sys.executable, "-c", script, self.dash, self.main_repo],
            stdout=subprocess.PIPE, text=True,
            env=dict(os.environ, PYTHONPATH=os.pathsep.join(sys.path)))
            for _ in range(4)]
        outs = sorted(p.communicate()[0] for p in procs)
        self.assertEqual(outs, ["F3\n", "F4\n", "F5\n", "F6\n"])

    def test_an_allocation_does_not_wait_for_the_dashboard_lock(self):
        # F998: an outage is declared by a row, and on 2026-11-16 the
        # allocator queued behind refreshes holding the dashboard lock for
        # 20+ minutes, the outage itself. Numbers have their own lock.
        self.followups("F2")
        os.makedirs(self.dash, exist_ok=True)
        held = open(os.path.join(self.dash, "lock"), "w")
        self.addCleanup(held.close)
        fcntl.flock(held, fcntl.LOCK_EX)
        script = (
            "import sys, dashboard_lanes as d\n"
            "env = d.Env(dashboard_dir=sys.argv[1], lanes_root='/nonexistent',"
            " agents_dir='/nonexistent', proc_root='/nonexistent',"
            " main_repo=sys.argv[2])\n"
            "d.main(['f-number', 'allocate', 'x'], env=env)\n")
        proc = subprocess.Popen(
            [sys.executable, "-c", script, self.dash, self.main_repo],
            stdout=subprocess.PIPE, text=True,
            env=dict(os.environ, PYTHONPATH=os.pathsep.join(sys.path)))
        try:
            # A hang guard only: the verdict is that it ends at all.
            out = proc.communicate(timeout=120)[0]
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.communicate()
            self.fail("f-number allocate waited for the dashboard lock")
        self.assertEqual(out, "F3\n")

    def test_empty_or_flag_text_is_refused(self):
        self.followups("F2")
        for args in (["allocate"], ["allocate", "  "],
                     ["allocate", "--help"], ["allocate", "a", "-b"]):
            with self.subTest(args=args):
                out, err = self.f_number(*args)
                self.assertEqual(out, "")
                self.assertIn("usage: f-number allocate TEXT...", err)
                self.assertEqual(self.queued(), [])

    def test_allocate_only_issues_the_number(self):
        # The row lands with the branch (land refuses a new row whose number
        # is not issued, F524): a clerk item too would land it twice.
        self.followups("F2")
        self.assertEqual(self.f_number("allocate", "teach", "the", "tool")[0],
                         "F3\n")
        self.assertEqual(self.queued(), [])

    def test_the_clerk_skips_an_add_row_whose_id_main_has(self):
        # The branch carried its own row and an old item asked the clerk
        # for it too (F524).
        self.followups("F2")
        for item in ("add row F2: has landed", "add row F9: not yet"):
            dashboard_lanes.main(
                ["clerk-queue", "add", "docs/plan/followups.tsv: " + item],
                stdin=io.StringIO(""), stdout=io.StringIO(),
                stderr=io.StringIO(), env=self.env)

        brief = self.drain()

        self.assertNotIn("add row F2", brief)
        self.assertIn("add row F9: not yet", brief)

    def test_a_queue_of_only_satisfied_rows_drains_to_nothing(self):
        self.followups("F2")
        dashboard_lanes.main(
            ["clerk-queue", "add", "docs/plan/followups.tsv: add row F2: x"],
            stdin=io.StringIO(""), stdout=io.StringIO(),
            stderr=io.StringIO(), env=self.env)

        self.assertEqual(self.drain(), "")
        self.assertEqual(self.queued(), [])

    def test_a_drained_number_stays_taken_until_its_row_is_on_main(self):
        # An item queued by the old allocate asks the clerk for the row;
        # the number stays issued while the clerk has not committed it.
        self.followups("F2")
        a = self.f_number("allocate", "one")[0]
        self.add_item("docs/plan/followups.tsv: add row F3: one")
        self.assertIn("add row F3", self.drain())
        b = self.f_number("allocate", "two")[0]
        self.assertEqual((a, b), ("F3\n", "F4\n"))

    def commit_subject(self, subject):
        subprocess.check_call(
            ["git", "commit", "-q", "--allow-empty", "-m", subject],
            cwd=self.main_repo)

    def drain(self):
        out = io.StringIO()
        dashboard_lanes.main(
            ["clerk-queue", "drain"], stdin=io.StringIO(""), stdout=out,
            stderr=io.StringIO(), env=self.env)
        return out.getvalue()

    def add_item(self, text):
        dashboard_lanes.main(
            ["clerk-queue", "add", text], stdin=io.StringIO(""),
            stdout=io.StringIO(), stderr=io.StringIO(), env=self.env)

    def test_a_number_in_a_merged_commit_subject_is_taken(self):
        # F255, F256 and F258 were step labels with no followups row yet.
        self.followups("F2")
        self.commit_subject("process: F258: do a thing")
        self.commit_subject("F255: another")
        self.commit_subject("3.2: F256: with a step")
        self.assertEqual(self.f_number("allocate", "x")[0], "F259\n")

    def test_a_number_inside_a_subject_text_is_not_a_step_label(self):
        self.followups("F2")
        self.commit_subject("plan: mention F90 in passing")
        self.assertEqual(self.f_number("allocate", "x")[0], "F3\n")

    def test_a_step_branch_of_another_lane_clone_is_taken(self):
        self.followups("F2")
        clone = os.path.join(self.lanes, "lane-3")
        subprocess.check_call(
            ["git", "clone", "-q", self.main_repo, clone],
            stderr=subprocess.DEVNULL)
        subprocess.check_call(["git", "branch", "step-F77-thing"], cwd=clone)
        self.assertEqual(self.f_number("allocate", "x")[0], "F78\n")

    def test_two_drains_before_a_clerk_commit_keep_numbers_taken(self):
        self.followups("F2")
        a = self.f_number("allocate", "one")[0]
        self.add_item("docs/plan/followups.tsv: add row F3: one")
        self.assertIn("add row F3", self.drain())
        self.add_item("an unrelated item")
        self.assertNotIn("F3", self.drain())
        b = self.f_number("allocate", "two")[0]
        self.assertEqual((a, b), ("F3\n", "F4\n"))

    def check(self, number):
        return self.f_number("check", number)[0]

    def test_check_says_issued_for_an_allocated_number(self):
        self.followups("F2")
        n = self.f_number("allocate", "one")[0].strip()
        self.assertEqual(self.check(n), "issued\n")

    def test_check_says_unissued_for_a_number_nobody_took(self):
        self.followups("F2")
        self.assertEqual(self.check("F9001"), "unissued\n")

    def test_check_counts_a_row_on_main(self):
        self.followups("F2", "F9002")
        self.assertEqual(self.check("F9002"), "issued\n")

    def test_check_counts_merged_work_on_main(self):
        self.followups("F2")
        self.commit_subject("process: F9003: merged")
        self.assertEqual(self.check("F9003"), "issued\n")

    def test_check_does_not_count_a_step_branch(self):
        self.followups("F2")
        subprocess.check_call(["git", "branch", "step-F9004"],
                              cwd=self.main_repo)
        self.assertEqual(self.check("F9004"), "unissued\n")

    def test_f260_counts_as_issued_from_the_start(self):
        self.followups("F2")
        self.assertEqual(self.check("F260"), "issued\n")

    def test_check_with_a_bad_number_says_nothing(self):
        out, err = self.f_number("check", "x")
        self.assertEqual(out, "")
        self.assertIn("usage: f-number check", err)

    def test_a_lane_that_is_not_a_git_repo_is_skipped(self):
        self.followups("F2")
        os.makedirs(os.path.join(self.lanes, "lane-3"))
        self.assertEqual(self.f_number("allocate", "x")[0], "F3\n")

    def test_a_lane_with_a_broken_git_refuses_to_allocate(self):
        self.followups("F2")
        lane = os.path.join(self.lanes, "lane-3")
        os.makedirs(lane)
        self.write(os.path.join(lane, ".git"), "gitdir: /nonexistent\n")
        out, err = self.f_number("allocate", "x")
        self.assertEqual(out, "")
        self.assertIn("dashboard_lanes: f-number", err)
        self.assertEqual(self.queued(), [])

    def test_check_with_a_failing_main_repo_gives_no_answer(self):
        self.followups("F2")
        subprocess.check_call(["git", "branch", "-m", "main", "trunk"],
                              cwd=self.main_repo)
        out, err = self.f_number("check", "F2")
        self.assertEqual(out, "")
        self.assertIn("dashboard_lanes: f-number", err)

    def test_a_missing_followups_file_allocates_f1(self):
        self.assertEqual(self.f_number("allocate", "x")[0], "F1\n")

    def test_a_git_failure_refuses_to_allocate(self):
        self.followups("F2")
        subprocess.check_call(["git", "branch", "-m", "main", "trunk"],
                              cwd=self.main_repo)
        out, err = self.f_number("allocate", "x")
        self.assertEqual(out, "")
        self.assertIn("dashboard_lanes: f-number", err)
        self.assertEqual(self.queued(), [])


class FNumberRowsTest(Fixture):
    """f-number rows: the lane's own check of land's rule (F1413)."""

    def setUp(self):
        super().setUp()
        self.commit_file("docs/plan/followups/F2.tsv", "F2\tx\n")
        self.lane = os.path.join(self.lanes, "lane-9")
        subprocess.check_call(
            ["git", "clone", "-q", self.main_repo, self.lane])
        for key, value in (("user.email", "test@example.com"),
                           ("user.name", "test")):
            subprocess.check_call(["git", "config", key, value],
                                  cwd=self.lane)

    def add_row(self, row_id):
        path = os.path.join(self.lane, "docs/plan/followups/%s.tsv" % row_id)
        self.write(path, "%s\tx\n" % row_id)
        subprocess.check_call(["git", "add", "-A"], cwd=self.lane)
        subprocess.check_call(["git", "commit", "-q", "-m", row_id],
                              cwd=self.lane)

    def register(self, *ids):
        os.makedirs(self.dash, exist_ok=True)
        self.write(self.env.path(dashboard_lanes.F_ISSUED),
                   "".join(i + "\n" for i in ids))

    def rows(self, *args):
        out, err = io.StringIO(), io.StringIO()
        code = dashboard_lanes.main(
            ["f-number", "rows", *(args or [self.lane])], stdin=io.StringIO(""),
            stdout=out, stderr=err, env=self.env)
        return code, out.getvalue(), err.getvalue()

    def test_rows_without_a_lane_is_a_usage_error(self):
        out, err = io.StringIO(), io.StringIO()
        code = dashboard_lanes.main(
            ["f-number", "rows"], stdin=io.StringIO(""),
            stdout=out, stderr=err, env=self.env)
        self.assertEqual(code, 2)
        self.assertEqual(out.getvalue() + err.getvalue(),
                         "usage: f-number rows LANE\n")

    def test_rows_with_two_lanes_is_a_usage_error(self):
        code, out, err = self.rows("a", "b")
        self.assertEqual((code, out + err),
                         (2, "usage: f-number rows LANE\n"))

    def test_a_lane_subdirectory_still_checks_new_rows(self):
        self.register()
        self.add_row("F3")
        code, out, err = self.rows(os.path.join(self.lane, "docs"))
        self.assertEqual((code, err), (1, ""))
        self.assertIn("unissued: docs/plan/followups/F3.tsv:", out)

    def test_a_stray_file_is_not_silently_skipped(self):
        self.register()
        self.add_row("stray")
        path = os.path.join(self.lane, "docs/plan/followups/stray.tsv")
        subprocess.check_call(["git", "mv", path, path[:-4]], cwd=self.lane)
        subprocess.check_call(["git", "commit", "-q", "-m", "stray file"],
                              cwd=self.lane)
        code, out, err = self.rows()
        self.assertEqual((code, err), (1, ""))
        self.assertIn("unissued: docs/plan/followups/stray:", out)

    def test_a_leading_zero_is_not_the_issued_id(self):
        self.register("F12")
        self.add_row("F012")
        code, out, err = self.rows()
        self.assertEqual((code, err), (1, ""))
        self.assertIn("unissued: docs/plan/followups/F012.tsv:", out)

    def test_an_empty_head_listing_is_no_answer(self):
        self.register()
        subprocess.check_call(["git", "rm", "-q", "-r", "docs"], cwd=self.lane)
        subprocess.check_call(["git", "commit", "-q", "-m", "remove rows"],
                              cwd=self.lane)
        self.assertEqual(self.rows(),
                         (2, "no answer: HEAD has no followups rows\n", ""))

    def test_an_unreadable_register_is_no_answer(self):
        self.add_row("F3")
        os.makedirs(self.env.path(dashboard_lanes.F_ISSUED))
        code, out, err = self.rows()
        self.assertEqual((code, err), (2, ""))
        self.assertIn("no answer: the register %s cannot be read:"
                      % self.env.path(dashboard_lanes.F_ISSUED), out)

    def test_a_seeded_new_row_passes_with_an_empty_register(self):
        self.register()
        self.add_row("F260")
        self.assertEqual(self.rows(), (0, "issued: F260\n", ""))

    def test_all_unissued_rows_are_named_in_number_order(self):
        self.register("F4")
        for row_id in ("F10", "F3", "F4"):
            self.add_row(row_id)
        message = ("unissued: docs/plan/followups/%s.tsv: take a number from "
                   "`python3 -I tools/agents/dashboard_lanes.py f-number allocate "
                   "TEXT` and renumber the row\n")
        self.assertEqual(self.rows(),
                         (1, message % "F3" + message % "F10", ""))

    def test_an_issued_new_row_passes(self):
        # F2, on origin/main, is in no register: rows from before the
        # register existed pass, as land passes them.
        self.register("F3")
        self.add_row("F3")
        self.assertEqual(self.rows(), (0, "issued: F3\n", ""))

    def test_an_unissued_new_row_is_refused_by_name(self):
        self.register("F4")
        self.add_row("F3")
        code, out, err = self.rows()
        self.assertEqual((code, err), (1, ""))
        self.assertEqual(
            out,
            "unissued: docs/plan/followups/F3.tsv: take a number from "
            "`python3 -I tools/agents/dashboard_lanes.py f-number allocate "
            "TEXT` and renumber the row\n")

    def test_no_new_row_passes(self):
        self.register()
        self.assertEqual(self.rows(), (0, "no new followups row\n", ""))

    def test_a_missing_register_is_no_answer(self):
        # In CI, where no allocator ran, the answer is visibly absent and
        # never a pass.
        self.add_row("F3")
        code, out, err = self.rows()
        self.assertEqual((code, err), (2, ""))
        self.assertEqual(
            out, "no answer: the register %s is missing\n"
            % self.env.path(dashboard_lanes.F_ISSUED))

    def test_a_lane_without_origin_main_is_no_answer(self):
        self.register("F3")
        self.add_row("F3")
        subprocess.check_call(["git", "remote", "remove", "origin"],
                              cwd=self.lane)
        code, out, _ = self.rows()
        self.assertEqual(code, 2)
        self.assertTrue(out.startswith("no answer: git failed in %s"
                                       % self.lane), out)


class ConsoleBalanceCommandTest(unittest.TestCase):
    """`console-balance` hands its arguments to console_balance.main and
    returns its code, so the hand audit the API credit's refusal asks for
    runs through Bazel; the Python freeze lets no new tool in (F1218)."""

    COOKIES = ("sessionKey=SECRETVALUE123; lastActiveOrg="
               "00000000-0000-4000-8000-0000000000aa")
    REPLY = {
        "amount": 17500, "amount_without_scoped_credits": 0, "tranches": [],
        "promo_tranches": [{
            "id": "00000000-0000-4000-8000-000000000001",
            "remaining_amount_minor_units": 17500,
            "granted_amount_minor_units": 20000,
            "granted_at": "2026-11-07T01:00:00Z",
            "expires_at": "2026-12-10T00:00:00Z",
            "scope": "api", "name": "API credit"}],
    }

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.dir = directory.name
        self.cookies = os.path.join(self.dir, "cookies")
        with open(self.cookies, "w", encoding="utf-8") as f:
            f.write(self.COOKIES)
        os.chmod(self.cookies, 0o600)
        self.ledger = os.path.join(self.dir, "ledger.jsonl")

    def audit(self, opener, cookies=None):
        out, err = io.StringIO(), io.StringIO()
        code = dashboard_lanes.main(
            ["console-balance", "audit", "--cookies", cookies or self.cookies,
             "--ledger", self.ledger],
            stdin=io.StringIO(""), stdout=out, stderr=err,
            console_opener=opener)
        return code, out.getvalue(), err.getvalue()

    def replying(self, body=None):
        class Response(io.BytesIO):
            url = "https://platform.claude.com/api/x"
            headers = {"Content-Type": "application/json"}

            def __enter__(self):
                return self

            def __exit__(self, *exc):
                return False

        return lambda request, timeout: Response(
            json.dumps(body or self.REPLY).encode())

    def test_a_clean_read_exits_zero(self):
        code, out, err = self.audit(self.replying())

        self.assertEqual((code, err), (0, ""), out)
        self.assertIn("baseline", out)

    def test_an_expired_session_exits_two(self):
        def opener(request, timeout):
            raise urllib.error.HTTPError(request.full_url, 401, "no", {}, None)

        code, _, err = self.audit(opener)

        self.assertEqual(code, 2, err)
        self.assertIn("SESSION EXPIRED", err)

    def test_a_missing_cookie_file_exits_one(self):
        code, _, err = self.audit(
            self.replying(), os.path.join(self.dir, "no-cookies"))

        self.assertEqual(code, 1, err)
        self.assertIn("the run is unaudited", err)

    def test_a_poisoned_ledger_exits_three(self):
        # A baseline of $200 left with nothing spent, then $175 left: the
        # Console shows $25 gone that the ledger never saw.
        with open(self.ledger + api_audit.AUDIT_SUFFIX, "w",
                  encoding="utf-8") as f:
            json.dump({"baseline": {
                "left_micro": 200000000, "settled_micro": 0,
                "bound_micro": 0, "read_at": "2026-11-08T00:00:00Z",
                "start": "2026-11-07T01:00:00Z"},
                "short": False, "unaudited": 1}, f)

        code, _, err = self.audit(self.replying())

        self.assertEqual(code, 3, err)

    def test_a_crashed_audit_does_not_read_as_clean(self):
        def opener(request, timeout):
            raise RuntimeError("boom")

        with self.assertRaises(RuntimeError):
            self.audit(opener)


if __name__ == "__main__":
    unittest.main()
