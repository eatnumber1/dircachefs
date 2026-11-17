# SPDX-License-Identifier: MIT
"""Tests for wake_orchestrator: routing by the switch file, the failure
paths and the log. The subprocess runner is injected; no real claude or
opencode runs.
"""

import contextlib
import io
import json
import os
import tempfile
import unittest
from unittest import mock

import foreman_session
import wake_orchestrator


class FakeRunner:

    def __init__(self, returncode=0, output=""):
        self.calls = []
        self.timeouts = []
        self.returncode = returncode
        self.output = output

    # The bound has no default: a call site that drops its bound is a
    # TypeError here, so each route's bound is pinned where it is made.
    def __call__(self, argv, stdin, timeout):
        self.calls.append((argv, stdin))
        self.timeouts.append(timeout)
        return self.returncode, self.output


class WakeTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.switch = os.path.join(tmp.name, "orchestrator")
        self.log = os.path.join(tmp.name, "sub", "wake.log")
        self.pending = os.path.join(tmp.name, "sub", "pending")

    def write_switch(self, text):
        with open(self.switch, "w", encoding="utf-8") as f:
            f.write(text)

    def wake(self, runner, message="hello"):
        return wake_orchestrator.wake(
            message, self.switch, self.log, runner, lambda: "T0").error

    def log_text(self):
        with open(self.log) as f:
            return f.read()

    def test_claude_code_sends_prompt_on_stdin(self):
        self.write_switch("claude-code Dircachefs Main\n")
        runner = FakeRunner(0, "done\nWAKE-SENT\n")
        self.assertIsNone(self.wake(runner, "wake up"))
        (argv, stdin), = runner.calls
        self.assertEqual(argv[:4], ["claude", "-p", "--model", "haiku"])
        self.assertNotIn("wake up", " ".join(argv))
        self.assertIn("wake up", stdin)
        self.assertIn("Dircachefs Main", stdin)
        self.assertIn("T0", self.log_text())
        self.assertIn("ok", self.log_text())

    def test_claude_code_without_wake_sent_fails(self):
        self.write_switch("claude-code Dircachefs Main")
        runner = FakeRunner(0, "WAKE-FAILED")
        error = self.wake(runner)
        self.assertIn("WAKE-SENT", error)
        self.assertEqual(len(runner.calls), 1)  # no second orchestrator
        self.assertIn("failed", self.log_text())

    def test_quoted_tokens_do_not_count_as_wake_sent(self):
        self.write_switch("claude-code Dircachefs Main")
        for out in ["Print WAKE-SENT if it was delivered, WAKE-FAILED "
                    "otherwise.", "WAKE-FAILED (not WAKE-SENT)"]:
            with self.subTest(out=out):
                self.assertIsNotNone(self.wake(FakeRunner(0, out)))

    def test_nonzero_exit_with_wake_sent_fails(self):
        self.write_switch("claude-code Dircachefs Main")
        self.assertIsNotNone(self.wake(FakeRunner(1, "WAKE-SENT\n")))

    def test_multiline_failure_is_one_log_line(self):
        self.write_switch("opencode s1")
        error = self.wake(FakeRunner(1, "line one\nline two\n\nthree"))
        self.assertIn("line one line two three", error)
        self.assertEqual(len(self.log_text().splitlines()), 1)

    def test_opencode_runs_session(self):
        self.write_switch("opencode ses_abc123\n")
        runner = FakeRunner(0, "")
        self.assertIsNone(self.wake(runner, "wake up"))
        (argv, _), = runner.calls
        self.assertEqual(
            argv, ["opencode", "run", "--session", "ses_abc123", "wake up"])

    def test_opencode_nonzero_fails(self):
        self.write_switch("opencode ses_abc123")
        runner = FakeRunner(1, "boom")
        error = self.wake(runner)
        self.assertIn("boom", error)
        self.assertEqual(len(runner.calls), 1)

    def test_missing_switch_file_fails_without_running(self):
        runner = FakeRunner()
        error = self.wake(runner)
        self.assertIn(self.switch, error)
        self.assertEqual(runner.calls, [])
        self.assertIn("failed", self.log_text())

    def test_malformed_switch_file_fails_without_running(self):
        for text in ["", "emacs foo", "opencode", "claude-code  \n",
                     "opencode a b", "claude-code Main\nopencode x",
                     "opencode a\tb"]:
            with self.subTest(text=text):
                self.write_switch(text)
                runner = FakeRunner()
                self.assertIsNotNone(self.wake(runner))
                self.assertEqual(runner.calls, [])

    def test_main_exits_nonzero_and_prints_error(self):
        self.write_switch("bogus")
        env = {"DCFS_ORCHESTRATOR_FILE": self.switch}
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            rc = wake_orchestrator.main(
                ["msg"], env, FakeRunner(), self.log)
        # The message is kept before the switch is read.
        self.assertEqual(rc, wake_orchestrator.KEPT_EXIT)
        self.assertIn("wake_orchestrator:", err.getvalue())
        self.assertIn("malformed switch file", err.getvalue())

    def test_main_usage(self):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            rc = wake_orchestrator.main([], {}, FakeRunner(), self.log)
        self.assertEqual(rc, 2)
        self.assertIn("usage:", err.getvalue())

    def test_help_prints_usage_and_delivers_nothing(self):
        self.write_switch("opencode s1")
        env = {"DCFS_ORCHESTRATOR_FILE": self.switch}
        for flag in ["--help", "-h"]:
            with self.subTest(flag=flag):
                runner = FakeRunner()
                out = io.StringIO()
                with contextlib.redirect_stdout(out):
                    rc = wake_orchestrator.main(
                        [flag], env, runner, self.log)
                self.assertEqual(rc, 0)
                self.assertIn("usage:", out.getvalue())
                self.assertEqual(runner.calls, [])
                self.assertFalse(os.path.exists(self.log))

    def unwritable_log(self):
        # A regular file where the log's directory should be.
        blocker = os.path.join(os.path.dirname(self.switch), "blocker")
        with open(blocker, "w", encoding="utf-8"):
            pass
        self.log = os.path.join(blocker, "wake.log")

    def test_unwritable_log_keeps_a_successful_delivery(self):
        self.write_switch("opencode s1")
        self.unwritable_log()
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.assertIsNone(self.wake(FakeRunner()))
        self.assertIn("cannot write log", err.getvalue())

    def test_unwritable_log_adds_to_a_failed_delivery(self):
        self.write_switch("opencode s1")
        self.unwritable_log()
        with contextlib.redirect_stderr(io.StringIO()):
            error = self.wake(FakeRunner(1, "boom"))
        self.assertIn("boom", error)
        self.assertIn("log is unwritable", error)

    def test_main_success(self):
        self.write_switch("opencode s1")
        env = {"DCFS_ORCHESTRATOR_FILE": self.switch}
        self.assertEqual(
            wake_orchestrator.main(["m"], env, FakeRunner(), self.log), 0)

    def wake_dispatched(self, runner, message, route):
        return wake_orchestrator.wake(
            message, self.switch, self.log, runner, lambda: "T0",
            dispatcher=route, pending_dir=self.pending).error

    # A route whose session has a state file (foreman_session.py) is not
    # resumed by the wake: the notice is sent through foreman_session.py,
    # which queues it and lets the drainer, holding the session lock, read it.
    # A wake that resumed the session itself ran beside a drainer's turn:
    # two live agents on one session (F539, formal/foreman_inbox.tla,
    # `wakeNoLock`).
    def sessions(self, session="abc-123"):
        directory = os.path.join(os.path.dirname(self.log), "sessions")
        os.makedirs(directory)
        state = os.path.join(directory, "foreman-3.session.json")
        with open(state, "w", encoding="utf-8") as f:
            json.dump({"lane": "/lane", "model": "opus", "backend": "claude",
                       "session": session}, f)
        return directory, state

    def wake_to_session(self, runner, message, route, directory):
        return wake_orchestrator.wake(
            message, self.switch, self.log, runner, lambda: "T0",
            dispatcher=route, pending_dir=self.pending,
            session_dir=directory).error

    def test_a_wake_of_a_foreman_session_is_sent_not_resumed(self):
        directory, state = self.sessions()
        runner = FakeRunner(0, "")
        self.assertIsNone(self.wake_to_session(
            runner, "run A finished", "claude abc-123 opus", directory))
        (argv, _), = runner.calls
        self.assertNotIn("--resume", argv)
        self.assertEqual(os.path.basename(argv[-4]), "foreman_session.py")
        # A run's end is a verdict: it passes admission as a deciding job
        # (F531), or a refused coordinator would never hear it. The flag
        # precedes the state file, and foreman_session's own parser takes
        # the exact argv: it refuses `STATE --deciding M` on any Python.
        self.assertEqual(argv[-3:], ["--deciding", state, "run A finished"])
        parsed = foreman_session.parse_args(argv[-3:])
        self.assertEqual((parsed.deciding, parsed.state_file, parsed.message),
                         (True, state, "run A finished"))

    def test_main_looks_for_the_state_file_beside_the_log(self):
        # main() passes the log's directory as the session directory: with
        # None the wake would resume the session beside the drainer (F539).
        state = os.path.join(os.path.dirname(self.log),
                             "foreman-3.session.json")
        os.makedirs(os.path.dirname(state))
        with open(state, "w", encoding="utf-8") as f:
            json.dump({"session": "abc-123"}, f)
        runner = FakeRunner(0, "")

        rc = wake_orchestrator.main(
            ["run A finished"], {"DCFS_DISPATCHER": "claude abc-123 opus"},
            runner, self.log)

        self.assertEqual(rc, 0)
        (argv, _), = runner.calls
        self.assertNotIn("--resume", argv)
        self.assertEqual(argv[-3:], ["--deciding", state, "run A finished"])

    def test_the_dispatcher_state_names_the_state_file(self):
        # A foreman session sets DCFS_DISPATCHER_STATE: the wake sends to
        # that file, with no state file beside the log to find.
        state = os.path.join(os.path.dirname(self.log), "mine.json")
        os.makedirs(os.path.dirname(state))
        with open(state, "w", encoding="utf-8") as f:
            json.dump({"session": "abc-123"}, f)
        runner = FakeRunner(0, "")

        rc = wake_orchestrator.main(
            ["run A finished"],
            {"DCFS_DISPATCHER": "claude abc-123 opus",
             "DCFS_DISPATCHER_STATE": state}, runner, self.log)

        self.assertEqual(rc, 0)
        (argv, _), = runner.calls
        self.assertEqual(argv[-3:], ["--deciding", state, "run A finished"])

    def test_a_dispatcher_state_that_is_no_file_is_an_error(self):
        runner = FakeRunner(0, "")
        err = io.StringIO()

        with contextlib.redirect_stderr(err):
            rc = wake_orchestrator.main(
                ["m"], {"DCFS_DISPATCHER": "claude abc-123 opus",
                        "DCFS_DISPATCHER_STATE": "/nonexistent/s.json"},
                runner, self.log)

        # The notice is kept before the route is looked at.
        self.assertEqual(rc, wake_orchestrator.KEPT_EXIT)
        self.assertIn("DCFS_DISPATCHER_STATE", err.getvalue())
        self.assertEqual(runner.calls, [])
        self.assertTrue(os.listdir(self.pending))

    def test_a_failed_send_is_kept_like_a_failed_delivery(self):
        directory, _ = self.sessions()
        route = "claude abc-123 opus"
        self.assertIn("exited 1", self.wake_to_session(
            FakeRunner(1, "no space"), "run A finished", route, directory))
        runner = FakeRunner(0, "")
        self.assertIsNone(self.wake_to_session(
            runner, "run B finished", route, directory))
        self.assertIn("run A finished", runner.calls[0][0][-1])
        self.assertIn("run B finished", runner.calls[0][0][-1])

    def test_a_route_with_no_state_file_is_resumed_as_before(self):
        directory, _ = self.sessions("another-session")
        runner = FakeRunner(0, "")
        with mock.patch.object(wake_orchestrator, "deliver",
                               return_value=None) as deliver:
            self.assertIsNone(self.wake_to_session(
                runner, "run A finished", "claude abc-123 opus", directory))
        deliver.assert_called_once()
        self.assertEqual(runner.calls, [])

    def test_failed_dispatcher_notice_is_kept_for_the_next_delivery(self):
        route = "claude-code Foreman 3"
        # An expired login: the first delivery fails.
        self.assertIn("exit 1", self.wake_dispatched(
            FakeRunner(1, "login expired"), "run A finished", route))
        self.assertTrue(os.listdir(self.pending))
        # After the login is back, the next notice carries the kept one.
        runner = FakeRunner(0, "WAKE-SENT\n")
        self.assertIsNone(self.wake_dispatched(runner, "run B finished", route))
        (_, stdin), = runner.calls
        self.assertIn("run A finished", stdin)
        self.assertIn("run B finished", stdin)
        self.assertLess(stdin.index("run A finished"),
                        stdin.index("run B finished"))
        # Delivered once only.
        runner = FakeRunner(0, "WAKE-SENT\n")
        self.assertIsNone(self.wake_dispatched(runner, "run C finished", route))
        self.assertNotIn("run A finished", runner.calls[0][1])
        self.assertNotIn("run B finished", runner.calls[0][1])

    def test_kept_notices_stay_through_repeated_failures_in_order(self):
        route = "claude-code Foreman 3"
        for name in ("A", "B"):
            self.wake_dispatched(
                FakeRunner(1, "login expired"), f"run {name} finished", route)
        runner = FakeRunner(0, "WAKE-SENT\n")
        self.assertIsNone(self.wake_dispatched(runner, "run C finished", route))
        stdin = runner.calls[0][1]
        self.assertEqual(
            [stdin.index(f"run {n} finished") for n in "ABC"],
            sorted(stdin.index(f"run {n} finished") for n in "ABC"))

    def test_kept_notice_goes_only_to_its_own_foreman(self):
        self.wake_dispatched(
            FakeRunner(1, "login expired"), "run A finished",
            "claude-code Foreman 3")
        runner = FakeRunner(0, "")
        self.assertIsNone(self.wake_dispatched(
            runner, "run B finished", "opencode ses_other"))
        self.assertNotIn("run A finished", runner.calls[0][0][-1])

    def test_orchestrator_wake_keeps_nothing(self):
        self.write_switch("claude-code Main")
        self.assertIsNotNone(self.wake(FakeRunner(1, "login expired")))
        self.assertFalse(os.path.exists(self.pending))

    # F972 (Main 516, 531; formal/main_inbox.tla): the switch route keeps a
    # failed message like the dispatcher routes do, and `dropOnFail`, the
    # bug that fails NoLoss, is what it did before: "three of your messages
    # to Main were lost yesterday".
    def wake_switched(self, runner, message, **kwargs):
        return wake_orchestrator.wake(
            message, self.switch, self.log, runner, lambda: "T0",
            pending_dir=self.pending, **kwargs).error

    def kept(self):
        return [os.path.join(self.pending, name)
                for name in sorted(os.listdir(self.pending))
                if name.endswith(".jsonl")]

    def test_a_failed_message_to_the_orchestrator_is_kept(self):
        self.write_switch("claude-code Main")
        error = self.wake_switched(FakeRunner(1, "login expired"), "A")
        self.assertIn("1 notice(s) kept", error)
        path, = self.kept()
        self.assertEqual(wake_orchestrator.read_pending(path), ["A"])
        self.assertIn("kept", self.log_text())

    def test_kept_messages_go_first_in_order_with_the_next_one(self):
        self.write_switch("claude-code Main")
        for name in "AB":
            self.wake_switched(FakeRunner(1, "login expired"), name)
        runner = FakeRunner(0, "WAKE-SENT\n")
        self.assertIsNone(self.wake_switched(runner, "C"))
        (_, stdin), = runner.calls
        self.assertTrue(stdin.endswith("MESSAGE: A\nB\nC"), stdin)
        self.assertEqual(self.kept(), [])
        # Cleared once: the next message goes alone.
        runner = FakeRunner(0, "WAKE-SENT\n")
        self.assertIsNone(self.wake_switched(runner, "D"))
        self.assertTrue(runner.calls[0][1].endswith("MESSAGE: D"))

    def test_a_message_the_switch_file_cannot_route_is_kept_too(self):
        # No switch file (or a malformed one) is a failure like any other:
        # the message waits for the next one.
        self.assertIsNotNone(self.wake_switched(FakeRunner(), "A"))
        self.write_switch("claude-code Main")
        runner = FakeRunner(0, "WAKE-SENT\n")
        self.assertIsNone(self.wake_switched(runner, "B"))
        self.assertTrue(runner.calls[0][1].endswith("MESSAGE: A\nB"))

    def test_kept_messages_for_main_are_not_a_foremans(self):
        self.write_switch("claude-code Main")
        self.wake_switched(FakeRunner(1, "login expired"), "for Main")
        runner = FakeRunner(0, "")
        self.assertIsNone(self.wake_dispatched(
            runner, "run B finished", "opencode ses_owner"))
        # The opencode route sends the text as the last argument and the
        # claude route on stdin: check both, so neither can carry it.
        argv, stdin = runner.calls[0]
        self.assertNotIn("for Main", " ".join(argv) + stdin)
        self.assertIn("run B finished", " ".join(argv) + stdin)
        self.assertEqual(len(self.kept()), 1)

    def test_main_keeps_what_the_orchestrator_switch_failed_to_send(self):
        self.write_switch("claude-code Main")
        env = {"DCFS_ORCHESTRATOR_FILE": self.switch}
        self.assertEqual(wake_orchestrator.main(
            ["m"], env, FakeRunner(1, "login expired"), self.log),
            wake_orchestrator.KEPT_EXIT)
        path, = self.kept()
        self.assertEqual(wake_orchestrator.read_pending(path), ["m"])

    # "Failed, kept" has an exit status of its own, so tell.py claims "kept"
    # only when the message is on disk.
    def test_the_kept_status_is_neither_failure_nor_usage(self):
        self.assertNotIn(wake_orchestrator.KEPT_EXIT, (0, 1, 2))

    def test_a_failure_before_the_message_is_on_disk_is_not_the_kept_status(
            self):
        self.write_switch("claude-code Main")
        path = os.path.join(self.pending, "orchestrator.jsonl")
        os.makedirs(self.pending)
        with open(path, "w", encoding="utf-8") as f:
            f.write('corrupt\n"B"\n')
        env = {"DCFS_ORCHESTRATOR_FILE": self.switch}
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            rc = wake_orchestrator.main(
                ["m"], env, FakeRunner(0, "WAKE-SENT\n"), self.log)
        self.assertEqual(rc, 1)

    def test_a_send_that_hangs_is_a_failed_send_that_keeps_the_batch(self):
        self.write_switch("claude-code Main")

        def hangs(argv, stdin, timeout):
            return wake_orchestrator.run_process(
                ["sleep", "60"], stdin, timeout)

        error = self.wake_switched(hangs, "A", send_timeout=0.2)
        self.assertIn("timed out", error)
        self.assertIn("1 notice(s) kept", error)
        runner = FakeRunner(0, "WAKE-SENT\n")
        self.assertIsNone(self.wake_switched(runner, "B"))
        self.assertTrue(runner.calls[0][1].endswith("MESSAGE: A\nB"))

    def test_truncated_pending_tail_does_not_block_delivery(self):
        route = "opencode ses_owner"
        self.wake_dispatched(FakeRunner(1, "quota"), "A finished", route)
        path, = [os.path.join(self.pending, name)
                 for name in os.listdir(self.pending) if name.endswith(".jsonl")]
        with open(path, "a", encoding="utf-8") as f:
            f.write('"interrupted')
        runner = FakeRunner()
        self.assertIsNone(self.wake_dispatched(runner, "B finished", route))
        self.assertEqual(runner.calls[0][0][-1], "A finished\nB finished")

    def test_corrupt_middle_pending_record_is_not_skipped(self):
        route = "opencode ses_owner"
        self.wake_dispatched(FakeRunner(1, "quota"), "A finished", route)
        path, = [os.path.join(self.pending, name)
                 for name in os.listdir(self.pending) if name.endswith(".jsonl")]
        with open(path, "a", encoding="utf-8") as f:
            f.write('corrupt middle record\n"B finished"\n')
        with open(path, encoding="utf-8") as f:
            original = f.read()
        with self.assertRaises(json.JSONDecodeError):
            wake_orchestrator.read_pending(path)
        runner = FakeRunner()
        error = self.wake_dispatched(runner, "C finished", route)
        self.assertIn("Expecting value", error)
        self.assertNotIn("notice(s) kept", error)
        self.assertEqual(runner.calls, [])
        with open(path, encoding="utf-8") as f:
            self.assertEqual(f.read(), original)

    def test_interrupted_pending_write_preserves_the_previous_file(self):
        path = self.switch
        wake_orchestrator.write_pending(path, ["A finished"])
        dumps = json.dumps

        def interrupted(value):
            if value == "C finished":
                raise OSError("interrupted write")
            return dumps(value)

        with mock.patch.object(json, "dumps", interrupted), \
                self.assertRaises(OSError):
            wake_orchestrator.write_pending(path, ["B finished", "C finished"])
        self.assertEqual(wake_orchestrator.read_pending(path), ["A finished"])

    def test_failed_pending_write_does_not_claim_the_notice_is_kept(self):
        with mock.patch.object(wake_orchestrator, "write_pending",
                               side_effect=OSError("disk full")):
            error = self.wake_dispatched(
                FakeRunner(1, "quota"), "A finished", "opencode ses_owner")
        self.assertIn("disk full", error)
        self.assertNotIn("notice(s) kept", error)
        self.assertNotIn("notice(s) kept", self.log_text())

    # Only the claude-code send is bounded: a haiku turn that only relays
    # the message, of a measured length (tell.WAKE_TIMEOUT). An opencode or
    # a resumed claude or agy route runs the coordinator's whole turn, of
    # no known length.
    def test_the_claude_code_send_alone_is_bounded(self):
        for route, timeout in (("claude-code Main",
                                wake_orchestrator.SEND_TIMEOUT),
                               ("opencode ses_main", None)):
            self.write_switch(route)
            runner = FakeRunner(0, "WAKE-SENT\n")
            self.wake(runner)
            self.assertEqual(runner.timeouts, [timeout], route)

    def test_a_resumed_coordinator_turn_is_not_bounded(self):
        for route in ("claude ses_c opus", "agy conv_a gemini-3.8-flash"):
            runner = FakeRunner(1, "")
            self.wake_dispatched(runner, "m", route)
            self.assertEqual(runner.timeouts, [None], route)


class RealRunnerTest(unittest.TestCase):

    def test_run_passes_stdin_and_captures_output(self):
        rc, out = wake_orchestrator.run_process(["cat"], "hi", None)
        self.assertEqual((rc, out), (0, "hi"))

    def test_run_gives_up_on_a_child_that_outlives_the_timeout(self):
        rc, out = wake_orchestrator.run_process(["sleep", "60"], "", 0.2)
        # timeout(1)'s status for a command that timed out.
        self.assertEqual(rc, 124)
        self.assertIn("timed out", out)

    def test_run_missing_binary(self):
        rc, out = wake_orchestrator.run_process(["/nonexistent/x"], "", None)
        self.assertNotEqual(rc, 0)
        self.assertIn("nonexistent", out)


if __name__ == "__main__":
    unittest.main()
