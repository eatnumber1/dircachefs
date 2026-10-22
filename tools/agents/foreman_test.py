# SPDX-License-Identifier: MIT
"""Unit tests for foreman.py (Gemini lane foreman)."""

import contextlib
import io
import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_lanes
import foreman

TESTDATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "testdata")

FAKE_AGY_SCRIPT = """#!/usr/bin/env python3
import json
import os
import sys

args = sys.argv[1:]


def emit_text(text):
    sys.stdout.write(
        json.dumps({
            "event": "step_update",
            "step_update": {"step_type": "agent_response", "text_delta": text},
        })
        + "\\n"
    )
    sys.stdout.flush()

log_file = os.environ.get("FAKE_AGY_LOG")
if log_file:
    with open(log_file, "a", encoding="utf-8") as f:
        f.write(json.dumps(args) + "\\n")

if "-p" in args and "/usage" in args:
    pct = os.environ.get("FAKE_AGY_WEEKLY_PCT", "50%")
    sys.stdout.write(
        "Gemini Models\\tFive Hour Limit Remaining\\t99%\\t"
        "2026-10-19T03:00:00Z\\n"
        "Gemini Models\\tWeekly Limit Remaining\\t" + pct
        + "\\t2026-10-24T03:07:32Z\\n"
    )
    sys.stdout.flush()
    sys.exit(0)

if "--mode" in args and "plan" in args and "--input-format" not in args:
    # Review mode: one JSON object, as agy --output-format json prints it.
    if "--output-format" not in args or (
        args[args.index("--output-format") + 1] != "json"
    ):
        sys.stderr.write("fake_agy: review needs --output-format json\\n")
        sys.exit(1)
    defects_file = os.environ.get("FAKE_AGY_DEFECTS_FILE")
    if defects_file and os.path.exists(defects_file):
        with open(defects_file, "r", encoding="utf-8") as f:
            content = f.read().strip()
        os.remove(defects_file)
    else:
        content = "NONE"
    review_mode = os.environ.get("FAKE_AGY_REVIEW_MODE")
    if review_mode == "garbage":
        sys.stdout.write("agy crashed\\n")
        sys.exit(1)
    error = None
    status = "SUCCESS"
    if review_mode == "error":
        content = ""
        status = "ERROR"
        error = "quota gone"
    sys.stdout.write(
        json.dumps({
            "conversation_id": "review-conv",
            "status": status,
            "response": content,
            "error": error,
            "duration_seconds": 1.0,
            "num_turns": 1,
            "usage": {
                "input_tokens": 1000,
                "output_tokens": 100,
                "thinking_tokens": 10,
                "cache_read_tokens": 5000,
                "total_tokens": 1100,
            },
        })
        + "\\n"
    )
    sys.stdout.flush()
    sys.exit(0)

if "--input-format" in args and "stream-json" in args:
    mode = os.environ.get("FAKE_AGY_STREAM_MODE", "normal")
    # Read user prompt event
    line = sys.stdin.readline()
    if not line:
        sys.exit(1)

    if mode == "exit_early":
        event = {
            "event": "step_update",
            "step_update": {
                "step_type": "agent_response",
                "text_delta": "failing before complete\\n",
            },
        }
        sys.stdout.write(json.dumps(event) + "\\n")
        sys.stdout.flush()
        sys.exit(1)

    if mode == "error_result":
        event = {
            "event": "result",
            "result": {
                "status": "ERROR",
                "response": "Resource exhausted / quota",
            },
        }
        sys.stdout.write(json.dumps(event) + "\\n")
        sys.stdout.flush()
        sys.exit(0)

    if mode == "mention_first":
        # JOB-COMPLETE inside a sentence is not the marker. The early-close
        # predicate is unit-tested; this checks the session still ends on the
        # bare line.
        emit_text("I will print JOB-COMPLETE when done.\\n")
        emit_text("More work.\\n")
        emit_text("JOB-COMPLETE\\n")
        sys.stdin.read()
        sys.stdout.write(
            json.dumps({
                "event": "result",
                "result": {"status": "SUCCESS", "num_turns": 1},
            })
            + "\\n"
        )
        sys.stdout.flush()
        sys.exit(0)

    if mode == "wrong_field":
        # Agent text is read from text_delta only; a text field is ignored.
        sys.stdout.write(
            json.dumps({
                "event": "step_update",
                "step_update": {
                    "step_type": "agent_response",
                    "text": "JOB-COMPLETE\\n",
                },
            })
            + "\\n"
        )
        sys.stdout.flush()
        sys.exit(0)

    # Normal stream-json mode:
    sys.stdout.write(
        json.dumps({
            "event": "init",
            "conversation_id": "stream-conv",
            "init": {"model": args[args.index("--model") + 1]},
        })
        + "\\n"
    )
    if mode == "garbage":
        sys.stdout.write("this is not json\\n")
        sys.stdout.flush()
    # 1. user_input step
    sys.stdout.write(
        json.dumps({
            "event": "step_update",
            "step_update": {"step_type": "user_input", "state": "DONE"},
        })
        + "\\n"
    )
    sys.stdout.flush()

    # 2. initial agent response
    sys.stdout.write(
        json.dumps({
            "event": "step_update",
            "step_update": {
                "step_type": "agent_response",
                "state": "ACTIVE",
                "text_delta": "Starting background job.\\n",
            },
        })
        + "\\n"
    )
    sys.stdout.flush()

    # 3. background completion system_message
    sys.stdout.write(
        json.dumps({
            "event": "step_update",
            "step_update": {
                "step_type": "system_message",
                "state": "DONE",
                "duration_seconds": 15.0,
            },
        })
        + "\\n"
    )
    sys.stdout.flush()

    # 4. agent response with JOB-COMPLETE
    sys.stdout.write(
        json.dumps({
            "event": "step_update",
            "step_update": {
                "step_type": "agent_response",
                "state": "DONE",
                "text_delta": "Work is done.\\nJOB-COMPLETE\\n",
            },
        })
        + "\\n"
    )
    sys.stdout.flush()

    # 5. wait for stdin EOF (foreman closes stdin on JOB-COMPLETE)
    sys.stdin.read()

    # 6. emit final result and exit
    sys.stdout.write(
        json.dumps({
            "event": "result",
            "result": {
                "status": "SUCCESS",
                "response": (
                    "Starting background job.\\nWork is done.\\nJOB-COMPLETE\\n"
                ),
                "num_turns": 1,
                "duration_seconds": 3.0,
                "usage": {
                    "input_tokens": 2000,
                    "output_tokens": 200,
                    "thinking_tokens": 20,
                    "cache_read_tokens": 9000,
                    "total_tokens": 2200,
                },
            },
        })
        + "\\n"
    )
    sys.stdout.flush()
    sys.exit(0)

sys.stderr.write("fake_agy: unrecognized arguments: " + " ".join(args) + "\\n")
sys.exit(1)
"""


class ForemanTest(unittest.TestCase):

    def setUp(self):
        self.temp_dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp_dir.cleanup)
        self.root = self.temp_dir.name

        # Set up fake agy script
        self.fake_agy_path = os.path.join(self.root, "fake_agy.py")
        with open(self.fake_agy_path, "w", encoding="utf-8") as f:
            f.write(FAKE_AGY_SCRIPT)
        st = os.stat(self.fake_agy_path)
        os.chmod(self.fake_agy_path, st.st_mode | stat.S_IEXEC)

        # Set up fake git repos: main_repo and lane
        self.main_repo = os.path.join(self.root, "main_repo")
        self.lane = os.path.join(self.root, "lane")
        os.makedirs(self.main_repo)
        os.makedirs(self.lane)

        # Initialize main_repo
        self._git(self.main_repo, ["init", "-b", "main"])
        self._git(self.main_repo, ["config", "user.email", "test@example.com"])
        self._git(self.main_repo, ["config", "user.name", "Test User"])
        test_file = os.path.join(self.main_repo, "hello.txt")
        with open(test_file, "w", encoding="utf-8") as f:
            f.write("hello\n")
        self._git(self.main_repo, ["add", "hello.txt"])
        self._git(self.main_repo, ["commit", "-m", "initial commit"])

        # Initialize lane
        self._git(self.lane, ["init", "-b", "main"])
        self._git(self.lane, ["config", "user.email", "test@example.com"])
        self._git(self.lane, ["config", "user.name", "Test User"])
        self._git(self.lane, ["remote", "add", "origin", self.main_repo])

        # Prompt file
        self.prompt_file = os.path.join(self.root, "prompt.txt")
        with open(self.prompt_file, "w", encoding="utf-8") as f:
            f.write("Test task prompt\n")

        self.out_dir = os.path.join(self.root, "out")
        self.dashboard = os.path.join(self.root, "dashboard")

    def _git(self, cwd, args):
        subprocess.run(["git"] + args, cwd=cwd, check=True, capture_output=True)

    def test_worker_and_clean_review_success(self):
        ret = foreman.run_foreman(
            step="test-step",
            lane=self.lane,
            branch="step-branch",
            prompt_file=self.prompt_file,
            out_dir=self.out_dir,
            agy_bin=self.fake_agy_path,
            environ={
                "DCFS_MAIN_REPO": self.main_repo,
                "DCFS_DASHBOARD_DIR": self.dashboard,
            },
        )
        self.assertEqual(ret, 0)

        # Check files created
        worker_jsonl = os.path.join(self.out_dir, "worker.jsonl")
        worker_out = os.path.join(self.out_dir, "worker.out")
        review_out = os.path.join(self.out_dir, "review1.out")
        summary_md = os.path.join(self.out_dir, "summary.md")
        usage_before = os.path.join(self.out_dir, "usage.before")
        usage_after = os.path.join(self.out_dir, "usage.after")

        self.assertTrue(os.path.exists(worker_jsonl))
        self.assertTrue(os.path.exists(worker_out))
        self.assertTrue(os.path.exists(review_out))
        self.assertTrue(os.path.exists(summary_md))
        self.assertTrue(os.path.exists(usage_before))
        self.assertTrue(os.path.exists(usage_after))

        with open(worker_out, "r", encoding="utf-8") as f:
            out_text = f.read()
        self.assertIn("Starting background job.", out_text)
        self.assertIn("JOB-COMPLETE", out_text)

        with open(review_out, "r", encoding="utf-8") as f:
            self.assertEqual(f.read().strip(), "NONE")

        with open(summary_md, "r", encoding="utf-8") as f:
            summary = f.read()
        self.assertIn("# test-step", summary)
        self.assertIn("branch step-branch in", summary)
        self.assertIn("## commits", summary)
        self.assertIn("## uncommitted", summary)
        self.assertIn("## last review\nNONE", summary)
        self.assertIn("## quota before / after", summary)

    def test_review_defects_and_fix_round(self):
        # Set up defect file for first review
        defects_file = os.path.join(self.root, "defects.txt")
        with open(defects_file, "w", encoding="utf-8") as f:
            f.write("foo.cc:10 — style.md:1.2 — missing ref — fix it")

        env = {
            "DCFS_MAIN_REPO": self.main_repo,
            "DCFS_DASHBOARD_DIR": self.dashboard,
            "FAKE_AGY_DEFECTS_FILE": defects_file,
        }
        ret = foreman.run_foreman(
            step="fix-step",
            lane=self.lane,
            branch="step-fix",
            prompt_file=self.prompt_file,
            out_dir=self.out_dir,
            agy_bin=self.fake_agy_path,
            environ=env,
        )
        self.assertEqual(ret, 0)

        # Both review1 and review2 ran, and fix1 ran
        review1 = os.path.join(self.out_dir, "review1.out")
        review2 = os.path.join(self.out_dir, "review2.out")
        fix1_jsonl = os.path.join(self.out_dir, "fix1.jsonl")
        fix1_out = os.path.join(self.out_dir, "fix1.out")

        self.assertTrue(os.path.exists(review1))
        self.assertTrue(os.path.exists(review2))
        self.assertTrue(os.path.exists(fix1_jsonl))
        self.assertTrue(os.path.exists(fix1_out))

        with open(review1, "r", encoding="utf-8") as f:
            self.assertIn("missing ref", f.read())
        with open(review2, "r", encoding="utf-8") as f:
            self.assertEqual(f.read().strip(), "NONE")

    def test_early_exit_without_job_complete(self):
        env = {
            "DCFS_MAIN_REPO": self.main_repo,
            "DCFS_DASHBOARD_DIR": self.dashboard,
            "FAKE_AGY_STREAM_MODE": "exit_early",
        }
        ret = foreman.run_foreman(
            step="fail-step",
            lane=self.lane,
            branch="step-fail",
            prompt_file=self.prompt_file,
            out_dir=self.out_dir,
            agy_bin=self.fake_agy_path,
            environ=env,
        )
        self.assertNotEqual(ret, 0)

        summary_md = os.path.join(self.out_dir, "summary.md")
        self.assertTrue(os.path.exists(summary_md))
        with open(summary_md, "r", encoding="utf-8") as f:
            summary = f.read()
        self.assertIn("## error", summary)
        self.assertIn("JOB-COMPLETE", summary)
        # Review should not have run
        self.assertFalse(
            os.path.exists(os.path.join(self.out_dir, "review1.out")))

    def test_error_result_stops_job(self):
        env = {
            "DCFS_MAIN_REPO": self.main_repo,
            "DCFS_DASHBOARD_DIR": self.dashboard,
            "FAKE_AGY_STREAM_MODE": "error_result",
        }
        ret = foreman.run_foreman(
            step="quota-step",
            lane=self.lane,
            branch="step-quota",
            prompt_file=self.prompt_file,
            out_dir=self.out_dir,
            agy_bin=self.fake_agy_path,
            environ=env,
        )
        self.assertNotEqual(ret, 0)

        summary_md = os.path.join(self.out_dir, "summary.md")
        self.assertTrue(os.path.exists(summary_md))
        with open(summary_md, "r", encoding="utf-8") as f:
            summary = f.read()
        self.assertIn("## error", summary)
        self.assertIn("Resource exhausted / quota", summary)

    def test_job_complete_inside_a_sentence_does_not_end_session(self):
        env = {
            "DCFS_MAIN_REPO": self.main_repo,
            "DCFS_DASHBOARD_DIR": self.dashboard,
            "FAKE_AGY_STREAM_MODE": "mention_first",
        }
        ret = foreman.run_foreman(
            step="mention-step",
            lane=self.lane,
            branch="step-mention",
            prompt_file=self.prompt_file,
            out_dir=self.out_dir,
            agy_bin=self.fake_agy_path,
            environ=env,
        )
        self.assertEqual(ret, 0)
        with open(os.path.join(self.out_dir, "worker.out"), "r",
                  encoding="utf-8") as f:
            out_text = f.read()
        self.assertIn("More work.", out_text)

    def test_job_complete_line_predicate(self):
        self.assertFalse(
            foreman.has_job_complete_line(
                "I will print JOB-COMPLETE when done."))
        self.assertTrue(foreman.has_job_complete_line("x\nJOB-COMPLETE\n"))
        self.assertTrue(foreman.has_job_complete_line("  JOB-COMPLETE  "))
        self.assertFalse(foreman.has_job_complete_line("JOB-COMPLETE."))

    def test_agent_text_is_read_from_text_delta_only(self):
        worker_out = os.path.join(self.root, "wrong.out")
        foreman.run_stream_session(
            agy_bin=self.fake_agy_path,
            model="m",
            prompt="p",
            out_jsonl_path=os.path.join(self.root, "wrong.jsonl"),
            out_txt_path=worker_out,
            lane=self.lane,
            environ={
                **os.environ,
                "FAKE_AGY_STREAM_MODE": "wrong_field",
            },
        )
        with open(worker_out, "r", encoding="utf-8") as f:
            self.assertNotIn("JOB-COMPLETE", f.read())

    def test_undecodable_agy_line_is_reported_and_skipped(self):
        env = {
            "DCFS_MAIN_REPO": self.main_repo,
            "DCFS_DASHBOARD_DIR": self.dashboard,
            "FAKE_AGY_STREAM_MODE": "garbage",
        }
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            ret = foreman.run_foreman(
                step="garbage-step",
                lane=self.lane,
                branch="step-garbage",
                prompt_file=self.prompt_file,
                out_dir=self.out_dir,
                agy_bin=self.fake_agy_path,
                environ=env,
            )
        self.assertEqual(ret, 0)
        self.assertIn("foreman: undecodable agy event: this is not json\n",
                      stderr.getvalue())

    def test_generate_summary_git_failure_propagates(self):
        os.makedirs(self.out_dir)
        with self.assertRaises(OSError):
            foreman.generate_summary(
                self.out_dir,
                "s",
                self.lane,
                "b",
                "base",
                git_bin=os.path.join(self.root, "no-such-git"),
            )

    def test_read_usage_failure_is_reported(self):
        text = foreman.read_usage(
            os.path.join(self.root, "no-such-agy"), self.lane
        )
        self.assertIn("usage meter failed", text)

    def test_default_out_dir(self):
        self.assertEqual(
            foreman.default_out_dir(
                "25.33", environ={"DCFS_FOREMAN_DIR": "/custom"}
            ),
            "/custom/25.33",
        )

    def _run(self, step="tok-step", env=None, **kwargs):
        environ = {
            "DCFS_MAIN_REPO": self.main_repo,
            "DCFS_DASHBOARD_DIR": self.dashboard,
        }
        environ.update(env or {})
        return foreman.run_foreman(
            step=step,
            lane=self.lane,
            branch="step-" + step,
            prompt_file=self.prompt_file,
            out_dir=self.out_dir,
            agy_bin=self.fake_agy_path,
            environ=environ,
            **kwargs,
        )

    def _tokens(self):
        with open(
            os.path.join(self.out_dir, "tokens.json"), "r", encoding="utf-8"
        ) as f:
            return json.load(f)

    def _ledger_rows(self):
        path = os.path.join(self.main_repo, "docs", "plan",
                            "dispatch-ledger.tsv")
        with open(path, "r", encoding="utf-8") as f:
            lines = f.read().splitlines()
        header = lines[0].split("\t")
        return [dict(zip(header, line.split("\t"))) for line in lines[1:]]

    def test_tokens_json_records_each_session(self):
        defects_file = os.path.join(self.root, "defects.txt")
        with open(defects_file, "w", encoding="utf-8") as f:
            f.write("foo.cc:10 \u2014 style \u2014 bad \u2014 fix it")
        self.assertEqual(
            self._run(
                env={"FAKE_AGY_DEFECTS_FILE": defects_file}, model="m-work",
                review_model="m-rev",
            ),
            0,
        )
        tokens = self._tokens()
        roles = [(s["role"], s["name"], s["model"]) for s in tokens["sessions"]]
        self.assertEqual(
            roles,
            [
                ("worker", "worker", "m-work"),
                ("review", "review1", "m-rev"),
                ("fix", "fix1", "m-work"),
                ("review", "review2", "m-rev"),
            ],
        )
        worker = tokens["sessions"][0]["usage"]
        self.assertEqual(worker["input_tokens"], 2000)
        self.assertEqual(worker["output_tokens"], 200)
        self.assertEqual(worker["thinking_tokens"], 20)
        self.assertEqual(worker["cache_read_tokens"], 9000)
        self.assertEqual(worker["total_tokens"], 2200)
        self.assertEqual(tokens["sessions"][1]["usage"]["total_tokens"], 1100)
        self.assertEqual(tokens["total"]["total_tokens"], 2 * 2200 + 2 * 1100)
        self.assertEqual(tokens["total"]["input_tokens"], 2 * 2000 + 2 * 1000)

    def test_summary_has_token_table(self):
        self.assertEqual(self._run(), 0)
        with open(
            os.path.join(self.out_dir, "summary.md"), "r", encoding="utf-8"
        ) as f:
            summary = f.read()
        self.assertIn("## tokens", summary)
        model = "gemini-3.8-flash-medium"
        self.assertIn(f"| worker | {model} | 2000 | 200 | 20 | 9000 | 2200 |",
                      summary)
        self.assertIn(f"| review | {model} | 1000 | 100 | 10 | 5000 | 1100 |",
                      summary)

    def test_failed_review_still_records_tokens(self):
        self.assertEqual(self._run(env={"FAKE_AGY_REVIEW_MODE": "error"}), 1)
        tokens = self._tokens()
        self.assertEqual(
            [s["role"] for s in tokens["sessions"]], ["worker", "review"]
        )
        with open(
            os.path.join(self.out_dir, "summary.md"), "r", encoding="utf-8"
        ) as f:
            self.assertIn("review ERROR: quota gone", f.read())

    def test_review_that_prints_no_json_fails_the_run(self):
        self.assertEqual(self._run(env={"FAKE_AGY_REVIEW_MODE": "garbage"}), 1)
        with open(
            os.path.join(self.out_dir, "summary.md"), "r", encoding="utf-8"
        ) as f:
            self.assertIn("review output is not JSON (code 1)", f.read())

    def test_worker_that_dies_before_a_result_records_zero_tokens(self):
        self.assertEqual(self._run(env={"FAKE_AGY_STREAM_MODE": "exit_early"}),
                         1)
        tokens = self._tokens()
        self.assertEqual([s["role"] for s in tokens["sessions"]], ["worker"])
        self.assertEqual(tokens["total"]["total_tokens"], 0)

    def test_one_ledger_row_per_run(self):
        self.assertEqual(self._run(step="25.99", model="gemini-3.8-flash-low"),
                         0)
        rows = self._ledger_rows()
        self.assertEqual(len(rows), 1)
        row = rows[0]
        self.assertEqual(row["step"], "25.99")
        self.assertEqual(row["agent"], "agy")
        self.assertEqual(row["model"], "gemini-3.8-flash")
        self.assertEqual(row["effort"], "low")
        # total_tokens plus cache reads, as the Claude rows count.
        self.assertEqual(row["tokens"], str(2200 + 1100 + 9000 + 5000))
        self.assertEqual(row["duration_s"], "4")
        self.assertEqual(row["input_tokens"], str(2000 + 1000))
        self.assertEqual(row["output_tokens"], str(200 + 100))
        self.assertEqual(row["cache_read_tokens"], str(9000 + 5000))
        self.assertEqual(row["rounds"], "1")
        self.assertEqual(
            row["notes"], "foreman mode=orchestrator; worker=2200; review1=1100"
        )

    def test_ledger_row_written_when_run_fails(self):
        self.assertEqual(self._run(env={"FAKE_AGY_STREAM_MODE": "exit_early"}),
                         1)
        rows = self._ledger_rows()
        self.assertEqual(len(rows), 1)
        self.assertIn("failed", rows[0]["notes"])

    def test_parse_stream_usage_recorded_session(self):
        usage = foreman.parse_stream_usage(
            os.path.join(TESTDATA, "gemini_worker_excerpt.jsonl")
        )
        self.assertEqual(usage.model, "gemini-3.8-flash-medium")
        self.assertEqual(usage.counts["input_tokens"], 221527)
        self.assertEqual(usage.counts["output_tokens"], 21751)
        self.assertEqual(usage.counts["thinking_tokens"], 13429)
        self.assertEqual(usage.counts["cache_read_tokens"], 3319437)
        self.assertEqual(usage.counts["total_tokens"], 243278)
        self.assertEqual(usage.subagent_calls, 0)

    def test_parse_stream_usage_without_result_sums_steps(self):
        path = os.path.join(self.root, "partial.jsonl")
        with open(
            os.path.join(TESTDATA, "gemini_worker_excerpt.jsonl"), "r",
            encoding="utf-8",
        ) as src, open(path, "w", encoding="utf-8") as dst:
            dst.writelines(
                line for line in src if '"event": "result"' not in line
            )
        usage = foreman.parse_stream_usage(path)
        self.assertEqual(usage.counts["total_tokens"], 14276 + 16051 + 18195)
        self.assertEqual(usage.counts["thinking_tokens"], 575 + 28 + 16)

    def test_parse_stream_usage_counts_subagent_calls(self):
        path = os.path.join(self.root, "sub.jsonl")
        with open(path, "w", encoding="utf-8") as f:
            for name in ("invoke_subagent", "run_command", "browser_subagent"):
                f.write(json.dumps({
                    "event": "step_update",
                    "step_update": {"step_type": "tool", "tool_name": name},
                }) + "\n")
        self.assertEqual(foreman.parse_stream_usage(path).subagent_calls, 2)

    def test_parse_review_json_error_recording(self):
        with open(
            os.path.join(TESTDATA, "agy_review_error.json"), "r",
            encoding="utf-8",
        ) as f:
            parsed = foreman.parse_review_json(f.read())
        self.assertEqual(parsed["status"], "ERROR")
        self.assertEqual(parsed["usage"]["total_tokens"], 0)

    def test_parse_review_json_success_recording(self):
        with open(
            os.path.join(TESTDATA, "agy_review_success.json"), "r",
            encoding="utf-8",
        ) as f:
            parsed = foreman.parse_review_json(f.read())
        self.assertEqual(parsed["status"], "SUCCESS")
        self.assertEqual(parsed["response"], "NONE\n")
        self.assertEqual(parsed["usage"]["input_tokens"], 44152)
        self.assertEqual(parsed["usage"]["output_tokens"], 800)
        self.assertEqual(parsed["usage"]["thinking_tokens"], 594)
        self.assertEqual(parsed["usage"]["total_tokens"], 44952)

    def test_parse_review_json_rejects_non_objects(self):
        self.assertIsNone(foreman.parse_review_json("not json\n"))
        self.assertIsNone(foreman.parse_review_json("[1]"))

    def test_single_mode_runs_one_worker_session_and_no_review(self):
        log_file = os.path.join(self.root, "agy_args.log")
        self.assertEqual(
            self._run(step="25.98", single=True,
                      env={"FAKE_AGY_LOG": log_file}),
            0,
        )
        tokens = self._tokens()
        self.assertEqual(
            [(s["role"], s["name"]) for s in tokens["sessions"]],
            [("single", "worker")],
        )
        self.assertEqual(tokens["total"]["total_tokens"], 2200)
        self.assertFalse(
            os.path.exists(os.path.join(self.out_dir, "review1.out")))
        with open(log_file, "r", encoding="utf-8") as f:
            calls = [json.loads(line) for line in f]
        self.assertFalse([c for c in calls if "plan" in c])
        row = self._ledger_rows()[0]
        self.assertEqual(row["rounds"], "0")
        self.assertEqual(row["notes"], "foreman mode=single; worker=2200")
        with open(
            os.path.join(self.out_dir, "summary.md"), "r", encoding="utf-8"
        ) as f:
            summary = f.read()
        self.assertNotIn("## last review", summary)
        self.assertIn("| single |", summary)

    def test_parent_is_recorded_in_the_ledger_row(self):
        self.assertEqual(self._run(step="25.99", single=True, parent="25.49"),
                         0)
        row = self._ledger_rows()[0]
        self.assertEqual(row["step"], "25.99")
        self.assertEqual(
            row["notes"], "foreman mode=single; parent=25.49; worker=2200"
        )
        self.assertEqual(dashboard_lanes.ledger_parent(row), "25.49")

    def test_no_parent_leaves_notes_unchanged(self):
        self.assertEqual(self._run(single=True), 0)
        row = self._ledger_rows()[0]
        self.assertNotIn("parent=", row["notes"])
        self.assertEqual(dashboard_lanes.ledger_parent(row), "")

    def test_low_weekly_pool_refuses_before_any_work(self):
        log_file = os.path.join(self.root, "agy_args.log")
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            ret = self._run(
                single=True,
                min_weekly_pct=20,
                env={"FAKE_AGY_WEEKLY_PCT": "15%", "FAKE_AGY_LOG": log_file},
            )
        self.assertEqual(ret, 2)
        self.assertIn("15%", stderr.getvalue())
        self.assertIn("--min-weekly-pct 20", stderr.getvalue())
        self.assertIn("too low for this job", stderr.getvalue())
        self.assertNotIn("--min-weekly-pct 0", stderr.getvalue())
        self.assertFalse(os.path.exists(self.out_dir))
        with open(log_file, "r", encoding="utf-8") as f:
            calls = [json.loads(line) for line in f]
        self.assertEqual(calls, [["-p", "/usage"]])
        self.assertFalse(
            os.path.exists(os.path.join(self.out_dir, "tokens.json")))
        self.assertFalse(
            os.path.exists(
                os.path.join(self.main_repo, "docs", "plan",
                             "dispatch-ledger.tsv")))
        self.assertFalse(os.path.exists(os.path.join(self.lane, "hello.txt")))

    def test_weekly_pool_at_the_threshold_runs(self):
        self.assertEqual(
            self._run(single=True,
                      min_weekly_pct=15,
                      env={"FAKE_AGY_WEEKLY_PCT": "15%"}),
            0,
        )

    def test_unreadable_weekly_pool_refuses(self):
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            ret = self._run(single=True, env={"FAKE_AGY_WEEKLY_PCT": "n/a"})
        self.assertEqual(ret, 2)
        self.assertIn("cannot read", stderr.getvalue())
        self.assertNotIn("--min-weekly-pct 0", stderr.getvalue())

    def test_default_threshold_runs_on_a_nearly_empty_pool(self):
        self.assertEqual(
            self._run(single=True, env={"FAKE_AGY_WEEKLY_PCT": "2%"}), 0
        )

    def test_default_threshold_refuses_an_empty_pool(self):
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            ret = self._run(single=True, env={"FAKE_AGY_WEEKLY_PCT": "0%"})
        self.assertEqual(ret, 2)
        self.assertIn("0%", stderr.getvalue())

    def test_fractional_percent_cell_is_unreadable_and_refuses(self):
        self.assertIsNone(foreman.weekly_remaining_pct(
            "Gemini Models\tWeekly Limit Remaining\t14.5%\tx\n"))
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            ret = self._run(single=True, env={"FAKE_AGY_WEEKLY_PCT": "14.5%"})
        self.assertEqual(ret, 2)
        self.assertIn("cannot read", stderr.getvalue())

    def test_empty_meter_is_unreadable(self):
        self.assertIsNone(foreman.weekly_remaining_pct(""))
        self.assertIn("no output", foreman.quota_refusal("", 1))

    def test_zero_threshold_skips_the_check(self):
        self.assertEqual(
            self._run(single=True,
                      min_weekly_pct=0,
                      env={"FAKE_AGY_WEEKLY_PCT": "n/a"}),
            0,
        )

    def test_weekly_remaining_pct_parses_the_weekly_line(self):
        text = (
            "Gemini Models\tFive Hour Limit Remaining\t99%\tx\n"
            "Gemini Models\tWeekly Limit Remaining\t42%\tx\n"
        )
        self.assertEqual(foreman.weekly_remaining_pct(text), 42)
        self.assertIsNone(
            foreman.weekly_remaining_pct("usage meter failed: x\n"))

    def test_main_takes_parent_and_min_weekly_pct(self):
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            ret = foreman.main([
                "25.97", self.lane, "--single", "--parent", "25.49",
                "--min-weekly-pct", "90", "--out", self.out_dir,
                "--agy-bin", self.fake_agy_path, "br", self.prompt_file,
            ])
        self.assertEqual(ret, 2)
        self.assertIn("--min-weekly-pct 90", stderr.getvalue())

    def test_single_mode_failure_is_recorded(self):
        self.assertEqual(
            self._run(single=True, env={"FAKE_AGY_STREAM_MODE": "exit_early"}),
            1)
        self.assertIn("failed", self._ledger_rows()[0]["notes"])
        self.assertFalse(
            os.path.exists(os.path.join(self.out_dir, "review1.out")))

    def _run_read_only(self, env=None, **kwargs):
        environ = {
            "DCFS_MAIN_REPO": self.main_repo,
            "DCFS_DASHBOARD_DIR": self.dashboard,
        }
        environ.update(env or {})
        return foreman.run_foreman(
            step="25.97",
            lane=self.lane,
            branch=None,
            prompt_file=self.prompt_file,
            out_dir=self.out_dir,
            agy_bin=self.fake_agy_path,
            environ=environ,
            git_bin=os.path.join(self.root, "no-such-git"),
            single=True,
            read_only=True,
            **kwargs,
        )

    def test_read_only_runs_plan_mode_without_touching_the_lane(self):
        log_file = os.path.join(self.root, "agy_args.log")
        self.assertEqual(
            self._run_read_only(env={"FAKE_AGY_LOG": log_file}), 0
        )
        with open(log_file, "r", encoding="utf-8") as f:
            calls = [json.loads(line) for line in f]
        stream = [c for c in calls if "stream-json" in c]
        self.assertEqual(len(stream), 1)
        self.assertEqual(stream[0][stream[0].index("--mode") + 1], "plan")
        with open(
            os.path.join(self.out_dir, "report.md"), "r", encoding="utf-8"
        ) as f:
            report = f.read()
        self.assertIn("Work is done.", report)
        self.assertNotIn("JOB-COMPLETE", report)
        with open(
            os.path.join(self.out_dir, "summary.md"), "r", encoding="utf-8"
        ) as f:
            summary = f.read()
        self.assertIn("read-only run in " + self.lane, summary)
        self.assertNotIn("## commits", summary)
        self.assertNotIn("## uncommitted", summary)
        self.assertIn("| single |", summary)
        row = self._tokens()["sessions"][0]
        self.assertEqual(row["role"], "single")
        self.assertEqual(
            self._ledger_rows()[0]["notes"],
            "foreman mode=read-only; worker=2200",
        )

    def test_read_only_failure_is_recorded(self):
        self.assertEqual(
            self._run_read_only(env={"FAKE_AGY_STREAM_MODE": "exit_early"}), 1
        )
        notes = self._ledger_rows()[0]["notes"]
        self.assertIn("mode=read-only", notes)
        self.assertIn("failed", notes)
        self.assertFalse(os.path.exists(os.path.join(self.out_dir,
                                                     "report.md")))

    def test_main_read_only_form_saves_report(self):
        with mock.patch.dict(
            os.environ,
            {
                "DCFS_MAIN_REPO": self.main_repo,
                "DCFS_DASHBOARD_DIR": self.dashboard,
            },
        ):
            ret = foreman.main([
                "25.96", self.lane, self.prompt_file, "--single", "--read-only",
                "--out", self.out_dir, "--agy-bin", self.fake_agy_path,
                "--git-bin", os.path.join(self.root, "no-such-git"),
            ])
        self.assertEqual(ret, 0)
        self.assertTrue(os.path.exists(os.path.join(self.out_dir, "report.md")))

    def test_default_mode_has_no_plan_flag_on_the_worker(self):
        log_file = os.path.join(self.root, "agy_args.log")
        self.assertEqual(self._run(env={"FAKE_AGY_LOG": log_file}), 0)
        with open(log_file, "r", encoding="utf-8") as f:
            calls = [json.loads(line) for line in f]
        stream = [c for c in calls if "stream-json" in c]
        self.assertNotIn("--mode", stream[0])

    def _parse_error(self, argv):
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr), self.assertRaises(SystemExit):
            foreman.main(argv)
        return stderr.getvalue()

    def test_review_model_with_single_is_refused(self):
        err = self._parse_error(
            ["s", self.lane, "b", self.prompt_file, "--single",
             "--review-model", "m"]
        )
        self.assertIn("--review-model", err)

    def test_read_only_without_single_is_refused(self):
        err = self._parse_error(
            ["s", self.lane, "b", self.prompt_file, "--read-only"]
        )
        self.assertIn("--read-only requires --single", err)

    def test_read_only_takes_no_branch_argument(self):
        err = self._parse_error(
            ["s", self.lane, "b", self.prompt_file, "--single", "--read-only"]
        )
        self.assertIn("takes no branch", err)
        err = self._parse_error(["s", self.lane, "b", "--single"])
        self.assertIn("branch and prompt_file", err)

    def test_custom_models_passed(self):
        log_file = os.path.join(self.root, "agy_args.log")
        env = {
            "DCFS_MAIN_REPO": self.main_repo,
            "DCFS_DASHBOARD_DIR": self.dashboard,
            "FAKE_AGY_LOG": log_file,
        }
        ret = foreman.run_foreman(
            step="model-step",
            lane=self.lane,
            branch="step-model",
            prompt_file=self.prompt_file,
            out_dir=self.out_dir,
            model="worker-model-x",
            review_model="review-model-y",
            agy_bin=self.fake_agy_path,
            environ=env,
        )
        self.assertEqual(ret, 0)

        with open(log_file, "r", encoding="utf-8") as f:
            calls = [json.loads(line) for line in f]

        worker_calls = [c for c in calls if "stream-json" in c]
        self.assertTrue(worker_calls)
        self.assertIn("worker-model-x", worker_calls[0])

        review_calls = [c for c in calls if "plan" in c]
        self.assertTrue(review_calls)
        self.assertIn("review-model-y", review_calls[0])


FAKE_CLAUDE_SCRIPT = """#!/usr/bin/env python3
import json
import os
import sys

args = sys.argv[1:]
log_file = os.environ.get("FAKE_CLAUDE_LOG")
if log_file:
    with open(log_file, "a", encoding="utf-8") as f:
        f.write(json.dumps(args) + "\\n")


def emit(event):
    sys.stdout.write(json.dumps(event) + "\\n")
    sys.stdout.flush()


def assistant(blocks, parent=None):
    emit({
        "type": "assistant",
        "parent_tool_use_id": parent,
        "message": {"role": "assistant", "content": blocks},
    })


def text(t):
    return {"type": "text", "text": t}


def result(**fields):
    event = {
        "type": "result",
        "subtype": "success",
        "is_error": False,
        "num_turns": 1,
        "result": "",
        "total_cost_usd": 0.5,
        "duration_ms": 3000,
        "modelUsage": {"claude-fake-1": {"costUSD": 0.5}},
        "usage": {
            "input_tokens": 2000,
            "cache_creation_input_tokens": 300,
            "cache_read_input_tokens": 9000,
            "output_tokens": 200,
            "output_tokens_details": {"thinking_tokens": 20},
        },
    }
    event.update(fields)
    emit(event)


if "-p" not in args or "--output-format" not in args:
    sys.stderr.write("fake_claude: needs -p and --output-format\\n")
    sys.exit(1)
mode = os.environ.get("FAKE_CLAUDE_STREAM_MODE", "normal")
if mode == "reject":
    # Exits without reading the prompt, as the CLI does for a flag it does
    # not know.
    sys.stderr.write("error: unknown option '--permission-prompts'\\n")
    sys.exit(2)
line = sys.stdin.readline()
if not line:
    sys.exit(1)
prompt = json.loads(line)
if prompt.get("type") != "user" or "JOB-COMPLETE" not in json.dumps(prompt):
    sys.stderr.write("fake_claude: bad input event: " + line)
    sys.exit(1)

emit({
    "type": "system",
    "subtype": "init",
    "model": args[args.index("--model") + 1] if "--model" in args else "dflt",
})
if mode == "exit_early":
    assistant([text("failing before complete\\n")])
    sys.exit(1)
if mode == "error_result":
    result(
        subtype="error_during_execution",
        is_error=True,
        result="API Error: 529 overloaded",
    )
    sys.exit(0)
if mode == "error_no_text":
    result(subtype="error_during_execution", is_error=True)
    sys.exit(0)
if mode == "turn_ends":
    # The turn ends without JOB-COMPLETE; the CLI then waits for input until
    # stdin closes, and exits.
    assistant([text("Started a background job.\\n")])
    result()
    sys.stdin.read()
    sys.exit(0)
if mode == "split_blocks":
    assistant([text("Work is done.")])
    assistant([text("JOB-COMPLETE")])
    result()
    sys.stdin.read()
    sys.exit(0)
if mode == "garbage":
    sys.stdout.write("this is not json\\n")
    sys.stdout.flush()
assistant([text("Starting background job.\\n")])
assistant([{"type": "tool_use", "id": "t1", "name": "Bash",
            "input": {"command": "ls"}}])
emit({"type": "user", "message": {"role": "user", "content": [
    {"type": "tool_result", "tool_use_id": "t1", "content": "hello.txt"}]}})
assistant([{"type": "tool_use", "id": "t2", "name": "Task", "input": {}}])
assistant([text("subagent noise JOB-COMPLETE\\n")], parent="t2")
if mode == "denials":
    emit({"type": "system", "subtype": "permission_denied",
          "tool_use_id": "t9", "tool_name": "Bash",
          "decision_reason_type": "mode",
          "decision_reason": "acceptEdits does not allow this",
          "message": "Permission to use Bash was denied"})
assistant([text("Work is done.\\nJOB-COMPLETE\\n")])
extra = {}
if mode == "denials":
    extra["permission_denials"] = [
        {"tool_name": "Edit", "tool_use_id": "t8",
         "tool_input": {"file_path": "/etc/hosts"}},
        {"tool_name": "Bash", "tool_use_id": "t9",
         "tool_input": {"command": "rm -rf /"}},
    ]
result(num_turns=2, result="Work is done.\\nJOB-COMPLETE\\n", **extra)
sys.stdin.read()
sys.exit(3 if mode == "exit_nonzero" else 0)
"""

FAKE_CLAUDE_USAGE_SCRIPT = """#!/usr/bin/env python3
import json
import os
import sys

log_file = os.environ.get("FAKE_CLAUDE_LOG")
if log_file:
    with open(log_file, "a", encoding="utf-8") as f:
        f.write(json.dumps(["usage"] + sys.argv[1:]) + "\\n")
used = os.environ.get("FAKE_CLAUDE_USED", "40%")
if used == "fail":
    sys.stderr.write("claude_usage: usage panel not found\\n")
    sys.exit(1)
sys.stdout.write(
    "Currentsession\\n0%used\\nResets12:50am(America/Los_Angeles)\\n"
    "Currentweek(allmodels)\\n\\u2588\\u2588\\u2588\\u258c" + used
    + "used\\nResetsOct23,1am(America/Los_Angeles)\\n"
)
"""


class ClaudeBackendTest(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        # The two repositories are built once, with git, and copied into
        # each test's directory: eight git processes per test otherwise.
        cls.repos_dir = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.repos_dir.cleanup)
        main_repo = os.path.join(cls.repos_dir.name, "main_repo")
        lane = os.path.join(cls.repos_dir.name, "lane")
        os.makedirs(main_repo)
        os.makedirs(lane)
        for repo in (main_repo, lane):
            cls._git(repo, ["init", "-b", "main"])
            cls._git(repo, ["config", "user.email", "test@example.com"])
            cls._git(repo, ["config", "user.name", "Test User"])
        with open(os.path.join(main_repo, "hello.txt"), "w") as f:
            f.write("hello\n")
        cls._git(main_repo, ["add", "hello.txt"])
        cls._git(main_repo, ["commit", "-m", "initial commit"])

    def setUp(self):
        self.temp_dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp_dir.cleanup)
        self.root = self.temp_dir.name
        self.fake_claude = self._script("fake_claude.py", FAKE_CLAUDE_SCRIPT)
        self.fake_usage = self._script("fake_usage.py",
                                       FAKE_CLAUDE_USAGE_SCRIPT)
        self.main_repo = os.path.join(self.root, "main_repo")
        self.lane = os.path.join(self.root, "lane")
        for name in ("main_repo", "lane"):
            shutil.copytree(
                os.path.join(self.repos_dir.name, name),
                os.path.join(self.root, name),
            )
        self.prompt_file = os.path.join(self.root, "prompt.txt")
        with open(self.prompt_file, "w", encoding="utf-8") as f:
            f.write("Test task prompt\n")
        self.out_dir = os.path.join(self.root, "out")
        self.dashboard = os.path.join(self.root, "dashboard")
        self.log_file = os.path.join(self.root, "claude.log")

    def _script(self, name, body):
        path = os.path.join(self.root, name)
        with open(path, "w", encoding="utf-8") as f:
            f.write(body)
        os.chmod(path, os.stat(path).st_mode | stat.S_IEXEC)
        return path

    @staticmethod
    def _git(cwd, args):
        subprocess.run(["git"] + args, cwd=cwd, check=True, capture_output=True)

    def _run(self, env=None, **kwargs):
        environ = {
            "DCFS_MAIN_REPO": self.main_repo,
            "DCFS_DASHBOARD_DIR": self.dashboard,
            "FAKE_CLAUDE_LOG": self.log_file,
        }
        environ.update(env or {})
        params = dict(
            step="25.95",
            lane=self.lane,
            branch="step-claude",
            prompt_file=self.prompt_file,
            out_dir=self.out_dir,
            backend="claude",
            model="haiku",
            claude_bin=self.fake_claude,
            claude_usage_cmd=[self.fake_usage],
            single=True,
            environ=environ,
        )
        params.update(kwargs)
        return foreman.run_foreman(**params)

    def _calls(self):
        with open(self.log_file, "r", encoding="utf-8") as f:
            return [json.loads(line) for line in f]

    def _session_calls(self):
        return [c for c in self._calls() if c[0] != "usage"]

    def _tokens(self):
        with open(os.path.join(self.out_dir, "tokens.json"), "r") as f:
            return json.load(f)

    def _ledger_rows(self):
        path = os.path.join(self.main_repo, "docs", "plan",
                            "dispatch-ledger.tsv")
        with open(path, "r", encoding="utf-8") as f:
            lines = f.read().splitlines()
        header = lines[0].split("\t")
        return [dict(zip(header, line.split("\t"))) for line in lines[1:]]

    def _out(self, name):
        with open(os.path.join(self.out_dir, name), "r", encoding="utf-8") as f:
            return f.read()

    def test_write_command(self):
        cmd = foreman.claude_command("claude", "sonnet", None, read_only=False)
        self.assertEqual(
            cmd,
            [
                "claude", "-p", "--input-format", "stream-json",
                "--output-format", "stream-json", "--verbose",
                "--model", "sonnet",
                "--permission-mode", "acceptEdits",
                "--permission-prompts", "none",
                "--allowedTools", "Bash,Read,Edit,Write,Glob,Grep,NotebookEdit",
            ],
        )
        self.assertNotIn("--dangerously-skip-permissions", cmd)
        self.assertNotIn("--effort", cmd)

    def test_read_only_command(self):
        cmd = foreman.claude_command("claude", "opus", "high", read_only=True)
        self.assertEqual(cmd[cmd.index("--permission-mode") + 1], "plan")
        self.assertEqual(cmd[cmd.index("--effort") + 1], "high")
        self.assertEqual(cmd[cmd.index("--model") + 1], "opus")
        self.assertNotIn("acceptEdits", cmd)
        self.assertNotIn("--allowedTools", cmd)
        self.assertNotIn("--dangerously-skip-permissions", cmd)

    def test_backend_is_chosen_by_model_name(self):
        for model in ("haiku", "sonnet", "opus", "fable", "claude-haiku-5-5",
                      "sonnet[1m]"):
            self.assertEqual(foreman.choose_backend("auto", model), "claude",
                             model)
        for model in ("gemini-3.8-flash-medium", "argon", "qwen"):
            self.assertEqual(foreman.choose_backend("auto", model), "agy",
                             model)
        self.assertEqual(foreman.choose_backend("agy", "haiku"), "agy")
        self.assertEqual(foreman.choose_backend("claude", "x"), "claude")

    def test_worker_session_runs_the_cli_in_the_lane(self):
        self.assertEqual(self._run(effort="low"), 0)
        calls = self._session_calls()
        self.assertEqual(len(calls), 1)
        self.assertIn("--effort", calls[0])
        self.assertEqual(calls[0][calls[0].index("--model") + 1], "haiku")
        out = self._out("worker.out")
        self.assertIn("Starting background job.", out)
        self.assertIn("Work is done.", out)
        self.assertNotIn("subagent noise", out)
        self.assertTrue(os.path.exists(os.path.join(self.lane, "hello.txt")),
                        "branch set up")

    def test_stream_events_become_usage(self):
        self.assertEqual(self._run(), 0)
        session = self._tokens()["sessions"][0]
        self.assertEqual(session["role"], "single")
        self.assertEqual(session["model"], "claude-fake-1")
        self.assertEqual(session["requested_model"], "haiku")
        self.assertEqual(session["subagent_calls"], 1)
        self.assertEqual(session["cost_usd"], 0.5)
        self.assertEqual(session["duration_s"], 3.0)
        usage = session["usage"]
        self.assertEqual(usage["input_tokens"], 2000)
        self.assertEqual(usage["output_tokens"], 200)
        self.assertEqual(usage["thinking_tokens"], 20)
        self.assertEqual(usage["cache_read_tokens"], 9000)
        self.assertEqual(usage["total_tokens"], 2200)
        self.assertEqual(session["cache_creation_tokens"], 300)

    def test_parse_recorded_claude_session(self):
        usage = foreman.parse_claude_stream_usage(
            os.path.join(TESTDATA, "claude_session_excerpt.jsonl")
        )
        # Answered by another model than the one asked for.
        self.assertEqual(usage.requested_model, "claude-haiku-5-5")
        self.assertEqual(usage.model, "claude-sonnet-5-5")
        self.assertEqual(usage.counts["input_tokens"], 2)
        self.assertEqual(usage.counts["output_tokens"], 4)
        self.assertEqual(usage.counts["cache_read_tokens"], 8859)
        self.assertEqual(usage.counts["total_tokens"], 6)
        self.assertEqual(usage.cache_creation_tokens, 15410)
        self.assertAlmostEqual(usage.cost_usd, 0.0625699)

    def test_error_result_fails_the_run(self):
        ret = self._run(env={"FAKE_CLAUDE_STREAM_MODE": "error_result"})
        self.assertEqual(ret, 1)
        summary = self._out("summary.md")
        self.assertIn("## error", summary)
        self.assertIn("claude result error_during_execution", summary)
        self.assertIn("API Error: 529 overloaded", summary)
        self.assertIn("failed", self._ledger_rows()[0]["notes"])

    def test_early_exit_fails_the_run(self):
        ret = self._run(env={"FAKE_CLAUDE_STREAM_MODE": "exit_early"})
        self.assertEqual(ret, 1)
        self.assertIn("claude exited before JOB-COMPLETE",
                      self._out("summary.md"))

    def test_undecodable_event_is_reported_and_skipped(self):
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            self.assertEqual(
                self._run(env={"FAKE_CLAUDE_STREAM_MODE": "garbage"}), 0)
        self.assertIn(
            "foreman: undecodable claude event: this is not json\n",
            stderr.getvalue(),
        )

    def test_ledger_row_has_cost_and_cache_creation(self):
        self.assertEqual(self._run(effort="low", parent="25.49"), 0)
        rows = self._ledger_rows()
        self.assertEqual(len(rows), 1)
        row = rows[0]
        self.assertEqual(row["agent"], "claude-cli")
        self.assertEqual(row["model"], "claude-fake-1")
        self.assertEqual(row["effort"], "low")
        self.assertEqual(row["tokens"], str(2200 + 9000 + 300))
        self.assertEqual(row["input_tokens"], "2000")
        self.assertEqual(row["output_tokens"], "200")
        self.assertEqual(row["cache_read_tokens"], "9000")
        self.assertEqual(row["cache_creation_tokens"], "300")
        self.assertEqual(row["rounds"], "0")
        self.assertEqual(
            row["notes"],
            "foreman mode=single; parent=25.49; worker=2200; cost_usd=0.5; "
            "requested=haiku",
        )
        self.assertEqual(dashboard_lanes.ledger_parent(row), "25.49")

    def test_read_only_uses_plan_mode_and_saves_report(self):
        self.assertEqual(
            self._run(
                read_only=True, branch=None,
                git_bin=os.path.join(self.root, "no-such-git"),
            ),
            0,
        )
        call = self._session_calls()[0]
        self.assertEqual(call[call.index("--permission-mode") + 1], "plan")
        report = self._out("report.md")
        self.assertIn("Work is done.", report)
        self.assertNotIn("JOB-COMPLETE", report)
        self.assertEqual(
            self._ledger_rows()[0]["notes"],
            "foreman mode=read-only; worker=2200; cost_usd=0.5; "
            "requested=haiku",
        )

    def test_summary_records_quota_and_tokens(self):
        self.assertEqual(self._run(), 0)
        summary = self._out("summary.md")
        self.assertIn("Currentweek(allmodels)", summary)
        self.assertIn(
            "| single | claude-fake-1 | 2000 | 200 | 20 | 9000 | 2200 |",
            summary)
        self.assertIn("cost $0.5000", summary)

    def test_weekly_remaining_pct_from_the_panel(self):
        panel = (
            "Currentsession\n0%used\nResets12:50am\n"
            "Currentweek(allmodels)\n\u2588\u2588\u258c99%used\nResetsOct23\n"
        )
        self.assertEqual(foreman.claude_weekly_remaining_pct(panel), 1)
        spaced = "Current week (all models)\n 7% used\n"
        self.assertEqual(foreman.claude_weekly_remaining_pct(spaced), 93)
        self.assertIsNone(
            foreman.claude_weekly_remaining_pct("Current session\n"))
        self.assertIsNone(foreman.claude_weekly_remaining_pct(""))

    def test_low_quota_refuses_before_any_work(self):
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            ret = self._run(min_weekly_pct=20, env={"FAKE_CLAUDE_USED": "85%"})
        self.assertEqual(ret, 2)
        self.assertIn("15%", stderr.getvalue())
        self.assertIn("--min-weekly-pct 20", stderr.getvalue())
        self.assertIn("too low for this job", stderr.getvalue())
        self.assertEqual(len(self._calls()), 1)
        self.assertEqual(self._calls()[0][0], "usage")
        self.assertFalse(os.path.exists(self.out_dir))
        self.assertFalse(os.path.exists(os.path.join(self.lane, "hello.txt")))
        self.assertFalse(
            os.path.exists(
                os.path.join(self.main_repo, "docs", "plan",
                             "dispatch-ledger.tsv")))

    def test_quota_at_the_threshold_runs(self):
        self.assertEqual(
            self._run(min_weekly_pct=15, env={"FAKE_CLAUDE_USED": "85%"}), 0
        )

    def test_default_threshold_runs_with_one_percent_left(self):
        self.assertEqual(self._run(env={"FAKE_CLAUDE_USED": "99%"}), 0)

    def test_default_threshold_refuses_an_empty_quota(self):
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            ret = self._run(env={"FAKE_CLAUDE_USED": "100%"})
        self.assertEqual(ret, 2)
        self.assertIn("0%", stderr.getvalue())

    def test_unreadable_quota_refuses(self):
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            ret = self._run(env={"FAKE_CLAUDE_USED": "fail"})
        self.assertEqual(ret, 2)
        self.assertIn("cannot read", stderr.getvalue())
        self.assertIn("$DCFS_MAIN_REPO", stderr.getvalue())
        self.assertEqual(self._session_calls(), [])

    def test_zero_threshold_skips_the_meter(self):
        self.assertEqual(
            self._run(min_weekly_pct=0, env={"FAKE_CLAUDE_USED": "fail"}), 0
        )
        self.assertEqual([c for c in self._calls() if c[0] == "usage"], [])

    def test_usage_meter_runs_in_the_main_repository(self):
        self.assertEqual(self._run(), 0)
        meter = [c for c in self._calls() if c[0] == "usage"]
        self.assertEqual(meter[0], ["usage", "--cwd", self.main_repo])

    def test_main_takes_backend_flags(self):
        ret = foreman.main([
            "25.94", self.lane, "br", self.prompt_file, "--single",
            "--model", "haiku", "--effort", "low", "--min-weekly-pct", "90",
            "--out", self.out_dir, "--claude-bin", self.fake_claude,
            "--claude-usage-cmd", self.fake_usage,
        ])
        self.assertEqual(ret, 2)  # 60% left, under 90.

    def test_default_usage_command_runs_claude_usage_py_in_agents_dir(self):
        agents_dir = os.path.join(self.root, "tools", "agents")
        os.makedirs(agents_dir)
        with open(os.path.join(agents_dir, "claude_usage.py"), "w") as f:
            f.write(FAKE_CLAUDE_USAGE_SCRIPT)
        cmd = foreman.default_claude_usage_cmd(agents_dir)
        self.assertEqual(
            cmd,
            [sys.executable, "-I", os.path.join(agents_dir, "claude_usage.py")],
        )
        self.assertEqual(
            self._run(claude_usage_cmd=None, agents_dir=agents_dir), 0
        )
        meter = [c for c in self._calls() if c[0] == "usage"]
        self.assertEqual(meter[0], ["usage", "--cwd", self.main_repo])

    def test_main_repo_follows_the_repo_convention(self):
        # As setup_git_branch and dashboard_lanes.py resolve it: never the
        # checkout foreman runs from, which may be a lane claude does not
        # trust.
        self.assertEqual(
            foreman.default_main_repo({}),
            os.path.expanduser("~/Sources/dircachefs"),
        )
        self.assertEqual(
            foreman.default_main_repo({"DCFS_MAIN_REPO": "/m"}), "/m"
        )


    def test_missing_usage_command_refuses(self):
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            ret = self._run(
                claude_usage_cmd=[os.path.join(self.root, "no-such-usage")]
            )
        self.assertEqual(ret, 2)
        self.assertIn("usage meter failed", stderr.getvalue())
        self.assertIn("cannot read", stderr.getvalue())
        self.assertFalse(os.path.exists(self.log_file))

    def test_empty_panel_is_unreadable(self):
        self.assertIsNone(foreman.claude_weekly_remaining_pct(""))
        self.assertIn("no output", foreman.claude_quota_refusal("", 1))

    def _write_jsonl(self, name, events):
        path = os.path.join(self.root, name)
        with open(path, "w", encoding="utf-8") as f:
            for event in events:
                f.write(json.dumps(event) + "\n")
        return path

    def test_usage_is_summed_over_results_and_cost_is_the_last(self):
        # Streaming input mode: each result's usage is its own turn's, while
        # total_cost_usd and modelUsage are running totals.
        def result(inp, out, think, read, create, cost, models):
            return {
                "type": "result",
                "total_cost_usd": cost,
                "duration_ms": 1000,
                "modelUsage": {m: {} for m in models},
                "usage": {
                    "input_tokens": inp,
                    "output_tokens": out,
                    "output_tokens_details": {"thinking_tokens": think},
                    "cache_read_input_tokens": read,
                    "cache_creation_input_tokens": create,
                },
            }

        path = self._write_jsonl("turns.jsonl", [
            {"type": "system", "subtype": "init", "model": "opus"},
            result(10, 20, 1, 100, 1000, 0.25, ["claude-a"]),
            result(30, 40, 2, 300, 3000, 0.75, ["claude-a", "claude-b"]),
        ])
        usage = foreman.parse_claude_stream_usage(path)
        self.assertEqual(usage.counts["input_tokens"], 40)
        self.assertEqual(usage.counts["output_tokens"], 60)
        self.assertEqual(usage.counts["thinking_tokens"], 3)
        self.assertEqual(usage.counts["cache_read_tokens"], 400)
        self.assertEqual(usage.counts["total_tokens"], 100)
        self.assertEqual(usage.cache_creation_tokens, 4000)
        self.assertEqual(usage.cost_usd, 0.75)
        # Not summed: the docs do not say duration_ms is per turn.
        self.assertEqual(usage.duration_s, 1.0)
        self.assertEqual(usage.model, "claude-a+claude-b")
        self.assertEqual(usage.requested_model, "opus")

    def test_without_a_result_only_input_and_cache_are_known(self):
        message = {"id": "m1", "model": "claude-x", "usage": {
            "input_tokens": 5, "output_tokens": 7,
            "cache_read_input_tokens": 11, "cache_creation_input_tokens": 13}}
        # One API message arrives as several events with the same id.
        events = [{"type": "assistant", "message": message}] * 2
        events.append({"type": "assistant",
                       "message": dict(message, id="m2", model="claude-y")})
        events.insert(0, {
            "type": "system",
            "subtype": "init",
            "model": "alias"
        })
        usage = foreman.parse_claude_stream_usage(
            self._write_jsonl("partial.jsonl", events))
        self.assertEqual(usage.counts["input_tokens"], 10)
        self.assertEqual(usage.counts["cache_read_tokens"], 22)
        self.assertEqual(usage.cache_creation_tokens, 26)
        # A message's output_tokens is a placeholder: unknown, never 0.
        self.assertIsNone(usage.counts["output_tokens"])
        self.assertIsNone(usage.counts["thinking_tokens"])
        self.assertIsNone(usage.counts["total_tokens"])
        self.assertIsNone(usage.cost_usd)
        self.assertEqual(usage.model, "claude-y")
        self.assertEqual(usage.requested_model, "alias")

    def test_model_falls_back_to_the_requested_one(self):
        usage = foreman.parse_claude_stream_usage(self._write_jsonl("m.jsonl", [
            {"type": "system", "subtype": "init", "model": "alias"}]))
        self.assertEqual(usage.model, "alias")

    def test_unknown_counts_stay_empty_in_the_ledger_and_tables(self):
        ret = self._run(
            effort="low", env={"FAKE_CLAUDE_STREAM_MODE": "exit_early"}
        )
        self.assertEqual(ret, 1)
        session = self._tokens()["sessions"][0]
        self.assertIsNone(session["usage"]["output_tokens"])
        self.assertIsNone(session["cost_usd"])
        self.assertIsNone(self._tokens()["total"]["total_tokens"])
        row = self._ledger_rows()[0]
        self.assertEqual(row["tokens"], "")
        self.assertEqual(row["output_tokens"], "")
        self.assertEqual(row["input_tokens"], "0")
        self.assertEqual(
            row["notes"],
            "foreman mode=single; worker=unknown; cost_usd=unknown; "
            "requested=haiku; failed",
        )
        summary = self._out("summary.md")
        self.assertIn(
            "| single | haiku | 0 | unknown | unknown | 0 | unknown |", summary)
        self.assertIn("cost unknown", summary)

    def test_a_turn_that_ends_without_job_complete_closes_stdin(self):
        ret = self._run(env={"FAKE_CLAUDE_STREAM_MODE": "turn_ends"})
        self.assertEqual(ret, 1)
        self.assertIn("claude exited before JOB-COMPLETE (code 0)",
                      self._out("summary.md"))
        self.assertIn("Started a background job.", self._out("worker.out"))

    def test_job_complete_split_across_blocks_without_newlines(self):
        ret = self._run(env={"FAKE_CLAUDE_STREAM_MODE": "split_blocks"})
        self.assertEqual(ret, 0)
        self.assertEqual(
            self._out("worker.out"), "Work is done.\nJOB-COMPLETE\n"
        )

    def test_nonzero_exit_after_job_complete_fails_the_run(self):
        ret = self._run(env={"FAKE_CLAUDE_STREAM_MODE": "exit_nonzero"})
        self.assertEqual(ret, 1)
        self.assertIn("claude exited with code 3", self._out("summary.md"))

    def test_error_result_without_text_still_says_why(self):
        ret = self._run(env={"FAKE_CLAUDE_STREAM_MODE": "error_no_text"})
        self.assertEqual(ret, 1)
        self.assertIn(
            "claude result error_during_execution: is_error set",
            self._out("summary.md"),
        )

    def test_a_cli_that_rejects_its_flags_is_an_error_not_a_traceback(self):
        # A prompt over the pipe's buffer, so that the write to a CLI that
        # has already exited fails (BrokenPipeError) however the two race.
        with open(self.prompt_file, "w", encoding="utf-8") as f:
            f.write("x" * 1_000_000)
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            ret = self._run(env={"FAKE_CLAUDE_STREAM_MODE": "reject"})
        self.assertEqual(ret, 1)
        self.assertIn("claude exited before JOB-COMPLETE (code 2)",
                      self._out("summary.md"))
        self.assertIn("unknown option", stderr.getvalue())

    def test_refused_calls_are_reported(self):
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            ret = self._run(env={"FAKE_CLAUDE_STREAM_MODE": "denials"})
        self.assertEqual(ret, 0)
        # The record is the result's permission_denials (with tool_input).
        denials = self._tokens()["sessions"][0]["permission_denials"]
        self.assertEqual(len(denials), 2)
        self.assertTrue(denials[0].startswith("Edit "), denials)
        self.assertTrue(denials[1].startswith("Bash "), denials)
        self.assertIn("rm -rf /", denials[1])
        # The system event is only a live line, from tool_name and message.
        self.assertIn(
            "foreman: claude denied Bash: Permission to use Bash was denied\n",
            stderr.getvalue(),
        )
        self.assertEqual(stderr.getvalue().count("claude refused a call"), 2)
        summary = self._out("summary.md")
        self.assertIn("## permission denials", summary)
        self.assertIn("- Edit ", summary)
        self.assertIn("/etc/hosts", summary)

    def test_denials_without_ids_or_names_are_still_listed(self):
        usage = foreman.parse_claude_stream_usage(self._write_jsonl("d.jsonl", [
            {"type": "result",
             "permission_denials": [{"tool_name": "A"}, {}]},
        ]))
        self.assertEqual(usage.permission_denials, ["A {}", "unknown tool {}"])

    def test_a_permission_denied_event_alone_is_not_the_record(self):
        usage = foreman.parse_claude_stream_usage(self._write_jsonl("e.jsonl", [
            {"type": "system", "subtype": "permission_denied",
             "tool_name": "Bash", "tool_use_id": "t1", "message": "no"},
        ]))
        self.assertEqual(usage.permission_denials, [])

    def test_a_clean_run_has_no_permission_denials(self):
        self.assertEqual(self._run(), 0)
        self.assertNotIn("permission_denials", self._tokens()["sessions"][0])
        self.assertNotIn("permission denials", self._out("summary.md"))
    def _parse_error(self, argv):
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr), self.assertRaises(SystemExit):
            foreman.main(argv)
        return stderr.getvalue()

    def test_claude_backend_requires_single(self):
        err = self._parse_error(
            ["s", self.lane, "b", self.prompt_file, "--backend", "claude"]
        )
        self.assertIn("--backend claude requires --single", err)

    def test_effort_needs_the_claude_backend(self):
        err = self._parse_error([
            "s", self.lane, "b", self.prompt_file, "--single", "--effort", "low"
        ])
        self.assertIn("--effort needs the claude backend", err)

    def test_agy_runs_are_unchanged_by_claude_flags(self):
        # An agy run never reads the Claude meter or starts claude.
        agy_log = os.path.join(self.root, "agy.log")
        fake_agy = self._script("fake_agy.py", FAKE_AGY_SCRIPT)
        ret = foreman.run_foreman(
            step="25.93",
            lane=self.lane,
            branch="b",
            prompt_file=self.prompt_file,
            out_dir=self.out_dir,
            agy_bin=fake_agy,
            single=True,
            claude_bin=self.fake_claude,
            claude_usage_cmd=[self.fake_usage],
            environ={
                "DCFS_MAIN_REPO": self.main_repo,
                "DCFS_DASHBOARD_DIR": self.dashboard,
                "FAKE_CLAUDE_LOG": self.log_file,
                "FAKE_AGY_LOG": agy_log,
            },
        )
        self.assertEqual(ret, 0)
        self.assertFalse(os.path.exists(self.log_file))
        self.assertEqual(self._ledger_rows()[0]["agent"], "agy")


if __name__ == "__main__":
    unittest.main()
