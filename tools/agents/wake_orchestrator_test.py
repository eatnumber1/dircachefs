# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for wake_orchestrator: routing by the switch file, the failure
paths and the log. The subprocess runner is injected; no real claude or
opencode runs.
"""

import contextlib
import fcntl
import io
import json
import os
import subprocess
import tempfile
import unittest
from unittest import mock

import foreman_session
import wake_orchestrator


class FakeRunner:

    def __init__(self, returncode=0, output=""):
        self.calls = []
        self.returncode = returncode
        self.output = output

    # No `timeout` parameter: a send with a bound is a TypeError here
    # (Main 657, 658: no wait, no bound).
    def __call__(self, argv, stdin):
        self.calls.append((argv, stdin))
        return self.returncode, self.output


class FakePopen:
    """Stands for subprocess.Popen: records each start and starts nothing,
    or raises `error`. The file behind each standard stream given as a
    descriptor is read at the start, while the caller holds it open (man 5
    proc, /proc/pid/fd), into `streams`."""

    def __init__(self, error=None):
        self.starts = []
        self.streams = []
        self.error = error

    def __call__(self, argv, **kwargs):
        self.starts.append((argv, kwargs))
        self.streams.append({
            stream: os.readlink(f"/proc/self/fd/{kwargs[stream]}")
            for stream in ("stdin", "stdout", "stderr")
            if isinstance(kwargs.get(stream), int) and kwargs[stream] >= 0})
        if self.error:
            raise self.error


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
            message, self.switch, self.log, runner, lambda: "T0")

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

    def test_a_malformed_switch_fails_the_drain_and_keeps_the_message(self):
        # The call queued the message; the drainer meets the switch file.
        self.write_switch("bogus")
        env = {"DCFS_ORCHESTRATOR_FILE": self.switch}
        self.assertEqual(self.queue(["msg"], env), 0)
        runner = FakeRunner()
        self.assertFalse(self.drain(runner))
        self.assertEqual(runner.calls, [])
        self.assertIn("malformed switch file", self.log_text())
        self.assertEqual(self.queued(), ["msg"])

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
            wake_orchestrator.main(["m"], env, FakeRunner(), self.log,
                                   popen=FakePopen()), 0)

    # F972 (Main 657, 658): the switch route is Main's inbox. A call queues
    # the message in main.inbox/ beside the log and returns; a detached
    # drainer, started only when none holds main.lock, does the sending
    # (formal/main_inbox.tla). The files are named here, not imported, so
    # that these tests fail on code without the inbox, not at import.
    def inbox_dir(self):
        return os.path.join(os.path.dirname(self.log), "main.inbox")

    def queued(self):
        """The texts of Main's inbox, in the order of their names."""
        try:
            names = sorted(os.listdir(self.inbox_dir()))
        except FileNotFoundError:
            return []
        texts = []
        for name in names:
            with open(os.path.join(self.inbox_dir(), name),
                      encoding="utf-8") as f:
                texts.append(f.read())
        return texts

    def queue(self, argv, env=None, popen=None):
        return wake_orchestrator.main(
            argv, env or {"DCFS_ORCHESTRATOR_FILE": self.switch},
            FakeRunner(), self.log, popen=popen or FakePopen())

    def take_lock(self):
        """The drainer's lock, as a started drainer holds it."""
        fd = os.open(os.path.join(os.path.dirname(self.log), "main.lock"),
                     os.O_RDWR | os.O_CREAT, 0o600)
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        return fd

    def lock_is_free(self):
        fd = os.open(os.path.join(os.path.dirname(self.log), "main.lock"),
                     os.O_RDWR | os.O_CREAT, 0o600)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return True
        except BlockingIOError:
            return False
        finally:
            os.close(fd)

    def drain(self, runner):
        return wake_orchestrator.drain(
            self.take_lock(), self.switch, self.log, runner, lambda: "T0")

    def test_main_queues_the_message_and_starts_a_drainer(self):
        self.write_switch("claude-code Main")
        env = {"DCFS_ORCHESTRATOR_FILE": self.switch,
               "DCFS_DISPATCHER_STATE": "/x/foreman-20.session.json",
               "KEEP": "1"}
        runner, popen = FakeRunner(), FakePopen()
        self.assertEqual(wake_orchestrator.main(
            ["m"], env, runner, self.log, popen=popen), 0)
        # Nothing is sent by the call: it returns once the message is in.
        self.assertEqual(runner.calls, [])
        self.assertEqual(self.queued(), ["m"])
        (argv, kwargs), = popen.starts
        self.assertEqual(argv[-4:-2], ["--drain-fd", argv[-3]])
        self.assertEqual(argv[-2:], ["--log", self.log])
        self.assertTrue(argv[-3].isdigit())
        self.assertEqual(kwargs["pass_fds"], (int(argv[-3]),))
        self.assertTrue(kwargs["start_new_session"])
        self.assertEqual(kwargs["stdin"], subprocess.DEVNULL)
        # The drainer's output goes to main.drain.log beside main.inbox/, as
        # a foreman drainer's goes to STATE.drain.log
        # (foreman_session.start_drainer).
        drain_log = os.path.join(os.path.dirname(self.log), "main.drain.log")
        self.assertEqual(popen.streams, [
            {"stdout": drain_log, "stderr": drain_log}])
        self.assertNotIn("timeout", kwargs)
        self.assertEqual(kwargs["env"], {
            "DCFS_ORCHESTRATOR_FILE": self.switch, "KEEP": "1"})
        # The call closed its copy of the lock: the drainer alone holds it.
        self.assertTrue(self.lock_is_free())

    def test_the_drainer_starts_without_the_senders_job(self):
        # The drainer runs Main's sends, not the sender's turn. It must scan
        # (liveness_scan.SUPPRESS), and must not charge its work to the
        # sender's job, reservation or origins, as a foreman drainer does not
        # (foreman_session.start_drainer, which starts it without them).
        self.write_switch("claude-code Main")
        sender = {"DCFS_LIVENESS_SCAN": "1", "DCFS_JOB": "j-1",
                  "DCFS_TURN_RESERVATION": "r-1", "DCFS_TURN_ORIGINS": "o-1"}
        popen = FakePopen()
        self.assertEqual(wake_orchestrator.main(
            ["m"], {"DCFS_ORCHESTRATOR_FILE": self.switch, "KEEP": "1",
                    **sender}, FakeRunner(), self.log, popen=popen), 0)
        (_, kwargs), = popen.starts
        self.assertEqual(kwargs["env"], {
            "DCFS_ORCHESTRATOR_FILE": self.switch, "KEEP": "1"})

    def test_a_message_queued_while_a_drainer_holds_the_lock_starts_none(
            self):
        os.makedirs(os.path.dirname(self.log))
        lock = self.take_lock()
        self.addCleanup(os.close, lock)
        popen = FakePopen()
        self.assertEqual(self.queue(["a"], popen=popen), 0)
        self.assertEqual(self.queue(["b"], popen=popen), 0)
        self.assertEqual(popen.starts, [])
        self.assertEqual(self.queued(), ["a", "b"])

    def test_a_drainer_that_cannot_start_leaves_the_message_queued(self):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            rc = self.queue(["m"], popen=FakePopen(OSError("no python")))
        self.assertEqual(rc, 0)
        self.assertEqual(self.queued(), ["m"])
        self.assertIn("no drainer started", err.getvalue())
        self.assertTrue(self.lock_is_free())

    def test_a_drain_log_that_cannot_be_opened_leaves_the_message_queued(
            self):
        # main.drain.log is opened before the drainer starts; a log that
        # cannot be opened (here a directory: EISDIR, man 2 open) is a
        # drainer that cannot start, said and left to the next call.
        os.makedirs(os.path.join(os.path.dirname(self.log), "main.drain.log"))
        popen = FakePopen()
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            rc = self.queue(["m"], popen=popen)
        self.assertEqual(rc, 0)
        self.assertIn("no drainer started", err.getvalue())
        self.assertEqual(self.queued(), ["m"])
        self.assertEqual(popen.starts, [])
        self.assertTrue(self.lock_is_free())

    def test_a_message_that_cannot_be_queued_exits_1(self):
        self.unwritable_log()
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.assertEqual(self.queue(["m"]), 1)
        self.assertIn("not queued", err.getvalue())

    def test_the_drainer_sends_the_batch_oldest_first_and_deletes_it(self):
        self.write_switch("claude-code Main")
        for text in ("A", "B"):
            self.queue([text])
        runner = FakeRunner(0, "WAKE-SENT\n")
        self.assertTrue(self.drain(runner))
        (_, stdin), = runner.calls
        self.assertTrue(stdin.endswith("MESSAGE: A\nB"), stdin)
        self.assertEqual(self.queued(), [])
        self.assertTrue(self.lock_is_free())
        self.assertIn("ok", self.log_text())

    def test_a_failed_send_leaves_the_batch_and_ends_the_drain(self):
        self.write_switch("claude-code Main")
        for text in ("A", "B"):
            self.queue([text])
        runner = FakeRunner(1, "login expired")
        self.assertFalse(self.drain(runner))
        self.assertEqual(len(runner.calls), 1)
        self.assertEqual(self.queued(), ["A", "B"])
        self.assertTrue(self.lock_is_free())
        self.assertIn("login expired", self.log_text())
        # The next drainer, a sweep's, sends them first, in order.
        runner = FakeRunner(0, "WAKE-SENT\n")
        self.queue(["C"])
        self.assertTrue(self.drain(runner))
        self.assertTrue(runner.calls[0][1].endswith("MESSAGE: A\nB\nC"))

    def test_a_message_queued_during_a_send_is_sent_by_the_same_drainer(
            self):
        self.write_switch("claude-code Main")
        self.queue(["A"])
        popen = FakePopen()
        calls = []

        def runner(argv, stdin):
            calls.append(stdin)
            if len(calls) == 1:
                # A sender finds the lock held and starts no drainer.
                self.queue(["B"], popen=popen)
            return 0, "WAKE-SENT\n"

        self.assertTrue(self.drain(runner))
        self.assertEqual(popen.starts, [])
        self.assertEqual([c.rsplit("MESSAGE: ", 1)[1] for c in calls],
                         ["A", "B"])
        self.assertEqual(self.queued(), [])

    def test_the_drainer_lists_again_after_it_releases_the_lock(self):
        # A message linked after the drainer's last (empty) listing, whose
        # sender found the lock still held, is the drainer's: it relists
        # after the release (the model's Relist; its bug noRelist).
        self.write_switch("claude-code Main")
        self.queue(["A"])
        popen = FakePopen()
        real = wake_orchestrator.inbox.listing
        empty = []

        def listing(paths, *args):
            names = real(paths, *args)
            if not names and not empty:
                empty.append(True)
                self.queue(["B"], popen=popen)
            return names

        runner = FakeRunner(0, "WAKE-SENT\n")
        with mock.patch.object(wake_orchestrator.inbox, "listing", listing):
            self.assertTrue(self.drain(runner))
        self.assertEqual(popen.starts, [])
        self.assertEqual(
            [stdin.rsplit("MESSAGE: ", 1)[1] for _, stdin in runner.calls],
            ["A", "B"])
        self.assertEqual(self.queued(), [])
        self.assertTrue(self.lock_is_free())

    def test_main_drains_with_the_lock_it_was_given(self):
        self.write_switch("opencode s1")
        self.queue(["A"])
        runner = FakeRunner()
        rc = wake_orchestrator.main(
            ["--drain-fd", str(self.take_lock()), "--log", self.log],
            {"DCFS_ORCHESTRATOR_FILE": self.switch}, runner,
            os.path.join(os.path.dirname(self.switch), "other.log"))
        self.assertEqual(rc, 0)
        self.assertEqual(runner.calls[0][0][-1], "A")
        self.assertEqual(self.queued(), [])

    def test_a_sweep_starts_a_drainer_only_for_messages_that_wait(self):
        # tell.py Main without a message is the sweep; here, its queueing.
        self.write_switch("opencode s1")
        self.assertEqual(self.queue(["A"], popen=FakePopen(OSError("x"))),
                         0)
        popen = FakePopen()
        self.assertIsNone(wake_orchestrator.main_inbox.send(
            None, os.path.dirname(self.log), {}, ["drainer"], popen))
        (argv, _), = popen.starts
        self.assertEqual(argv[0], "drainer")
        self.assertEqual(self.queued(), ["A"])
        self.assertTrue(self.drain(FakeRunner()))
        popen = FakePopen()
        wake_orchestrator.main_inbox.send(
            None, os.path.dirname(self.log), {}, ["drainer"], popen)
        self.assertEqual(popen.starts, [])

    def test_the_switch_route_keeps_no_pending_file(self):
        # Main's inbox replaces pending/orchestrator.jsonl.
        self.write_switch("claude-code Main")
        self.queue(["A"])
        self.assertFalse(self.drain(FakeRunner(1, "login expired")))
        self.assertFalse(os.path.exists(self.pending))

    def wake_dispatched(self, runner, message, route):
        return wake_orchestrator.wake(
            message, self.switch, self.log, runner, lambda: "T0",
            dispatcher=route, pending_dir=self.pending)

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
            session_dir=directory)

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

        self.assertEqual(rc, 1)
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


class RealRunnerTest(unittest.TestCase):

    def test_run_passes_stdin_and_captures_output(self):
        rc, out = wake_orchestrator.run_process(["cat"], "hi")
        self.assertEqual((rc, out), (0, "hi"))

    def test_run_missing_binary(self):
        rc, out = wake_orchestrator.run_process(["/nonexistent/x"], "")
        self.assertNotEqual(rc, 0)
        self.assertIn("nonexistent", out)


if __name__ == "__main__":
    unittest.main()
