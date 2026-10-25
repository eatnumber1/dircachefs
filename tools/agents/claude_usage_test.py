# SPDX-License-Identifier: MIT
"""Tests for panel parsing and serialized PTY reader lifetimes."""

import contextlib
import fcntl
import io
import os
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import claude_usage

# A synthetic capture, not a recording of claude: cursor-forward moves
# (ESC [ n C) stand where claude's panel puts its spacing.
FIXTURE = (
    b"\x1b[2J\x1b[H"
    b"Current\x1b[1Csession\x1b[3C12%\r\n"
    b"Resets\x1b[1C2pm\r\n"
    b"\x1b[31mWeekly\x1b[0m\x1b[1Cusage\x1b[2C3%\r\n"
    b"What's\x1b[1Ccontributing\r\n"
)


class CleanTest(unittest.TestCase):

    def test_cursor_forward_becomes_spaces(self):
        text = claude_usage.clean(b"a\x1b[3Cb")
        self.assertEqual(text, "a   b")

    def test_cursor_position_and_colour_become_space_and_nothing(self):
        text = claude_usage.clean(b"a\x1b[2;5Hb\x1b[31mc\x1b[0m")
        self.assertEqual(text, "a bc")


class PanelDoneTest(unittest.TestCase):

    def test_not_done_before_the_footer(self):
        self.assertFalse(claude_usage.panel_done(FIXTURE[:40]))

    def test_done_once_the_footer_has_drawn(self):
        self.assertTrue(claude_usage.panel_done(FIXTURE))


class ExtractPanelTest(unittest.TestCase):

    def test_keeps_the_panel_with_collapsed_whitespace(self):
        panel = claude_usage.extract_panel(claude_usage.clean(FIXTURE))
        self.assertEqual(
            panel,
            "Current session 12%\nResets 2pm\nWeekly usage 3%",
        )

    def test_uses_the_last_panel_drawn(self):
        text = claude_usage.clean(FIXTURE + FIXTURE)
        self.assertEqual(
            claude_usage.extract_panel(text).count("Current session"), 1
        )

    def test_none_without_the_footer(self):
        text = claude_usage.clean(FIXTURE[: FIXTURE.index(b"What")])
        self.assertIsNone(claude_usage.extract_panel(text))

    def test_none_without_the_header_before_the_footer(self):
        self.assertIsNone(
            claude_usage.extract_panel("What's contributing\nCurrent session")
        )


class ClaudeProgramTest(unittest.TestCase):
    """A timer's PATH may lack claude, so its path can be given."""

    def test_claude_is_looked_up_by_name_by_default(self):
        self.assertEqual(claude_usage.parse_args([]).claude, "claude")

    def test_a_given_path_is_the_program(self):
        args = claude_usage.parse_args(["--claude", "/opt/claude"])
        self.assertEqual(args.claude, "/opt/claude")

    def test_a_claude_that_is_not_found_is_named_before_the_fork(self):
        with tempfile.TemporaryDirectory() as root:
            missing = os.path.join(root, "claude")
            err = io.StringIO()
            with contextlib.redirect_stderr(err):
                code = claude_usage.main(["--claude", missing])
        self.assertEqual(code, 1)
        self.assertEqual(
            err.getvalue(),
            'claude_usage: claude not found (looked up as "%s")\n' % missing,
        )


class ReaderLockTest(unittest.TestCase):

    def test_concurrent_processes_wait_for_the_same_lock(self):
        self.check_serialized_readers()

    def test_contention_check_rejects_a_skipped_lock(self):
        with self.assertRaisesRegex(AssertionError,
                                    "reader lifetime is not locked"):
            self.check_serialized_readers(skip_lock=True)

    def check_serialized_readers(self, skip_lock=False):
        skip_lock = skip_lock or bool(os.environ.get("DCFS_TEST_SKIP_USAGE_LOCK"))
        with tempfile.TemporaryDirectory() as home:
            events = os.path.join(home, "events")
            readers = []
            try:
                for name in ("first", "second"):
                    reader = subprocess.Popen(
                        [sys.executable, __file__, "--reader-worker"],
                        env=dict(os.environ, HOME=home,
                                 PYTHONPATH=os.path.dirname(
                                     claude_usage.__file__),
                                 READER_NAME=name, READER_EVENTS=events,
                                 SKIP_USAGE_LOCK="1" if skip_lock else ""),
                        stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                        stderr=subprocess.PIPE, text=True)
                    readers.append(reader)
                    self.assertEqual(reader.stderr.readline(), "locking\n")
                    if name == "first":
                        event = reader.stderr.readline()
                        if event != "fork\n":
                            _, error = reader.communicate()
                            self.fail(f"reader did not fork: {event}{error}")
                readers[0].stdin.write("cleanup\n")
                readers[0].stdin.flush()
                for reader in readers:
                    output, error = reader.communicate()
                    self.assertEqual(reader.returncode, 0, error)
                    self.assertIn("Current session 12%", output)
                with open(events, encoding="utf-8") as recorded:
                    self.assertEqual(recorded.read().splitlines(), [
                        "first fork", "first reap", "first close",
                        "second fork", "second reap", "second close",
                    ])
            finally:
                for reader in readers:
                    if reader.poll() is None:
                        reader.kill()
                    reader.communicate()

    def test_lock_directory_failure_refuses_without_forking(self):
        with tempfile.TemporaryDirectory() as home:
            with open(os.path.join(home, ".cache"), "w"):
                pass
            error = io.StringIO()
            with (mock.patch.object(claude_usage.pty, "fork") as fork,
                  contextlib.redirect_stderr(error)):
                code = claude_usage.main(
                    ["--claude", sys.executable], environ={"HOME": home})
            self.assertEqual(code, 1)
            fork.assert_not_called()
            self.assertIn("claude_usage:", error.getvalue())

    def test_fork_failure_releases_lock(self):
        with tempfile.TemporaryDirectory() as home:
            with (mock.patch.object(claude_usage.pty, "fork",
                                    side_effect=OSError("fork failed")),
                  contextlib.redirect_stderr(io.StringIO()) as error):
                code = claude_usage.main(
                    ["--claude", sys.executable], environ={"HOME": home})
            self.assertEqual(code, 1)
            self.assertIn("fork failed", error.getvalue())
            with open(os.path.join(home, ".cache", "dcfs",
                                   "claude-usage.lock"), "a") as guard:
                fcntl.flock(guard, fcntl.LOCK_EX | fcntl.LOCK_NB)

    def test_open_and_lock_failures_refuse_without_forking(self):
        for target in ("builtins.open", "fcntl.flock"):
            with (self.subTest(target=target),
                  tempfile.TemporaryDirectory() as home):
                error = io.StringIO()
                with (mock.patch(target, side_effect=OSError("lock failed")),
                      mock.patch.object(claude_usage.pty, "fork") as fork,
                      contextlib.redirect_stderr(error)):
                    code = claude_usage.main(
                        ["--claude", sys.executable], environ={"HOME": home})
                self.assertEqual(code, 1)
                fork.assert_not_called()
                self.assertIn("lock failed", error.getvalue())

    def test_panel_and_cleanup_failures_release_lock(self):
        for failure in ("missing-panel", "read", "reap", "already-exited"):
            with (self.subTest(failure=failure),
                  tempfile.TemporaryDirectory() as home):
                error = io.StringIO()
                with (mock.patch.object(claude_usage.pty, "fork",
                                        return_value=(123, 456)),
                      mock.patch.object(claude_usage, "read_for",
                                        return_value=(b"Try What's "
                                                      b"contributing")) as read,
                      mock.patch.object(claude_usage.os, "write"),
                      mock.patch.object(claude_usage.os, "kill") as kill,
                      mock.patch.object(claude_usage.os, "waitpid") as wait,
                      mock.patch.object(claude_usage.os, "close") as close,
                      contextlib.redirect_stderr(error)):
                    if failure == "read":
                        read.side_effect = OSError("read failed")
                    if failure == "reap":
                        wait.side_effect = OSError("reap failed")
                    if failure == "already-exited":
                        kill.side_effect = ProcessLookupError()
                    code = claude_usage.main(
                        ["--claude", sys.executable], environ={"HOME": home})
                    self.assertEqual(code, 1)
                    wait.assert_called_once_with(123, 0)
                    close.assert_called_once_with(456)
                if failure in ("missing-panel", "already-exited"):
                    self.assertIn("usage panel not found", error.getvalue())
                with open(os.path.join(home, ".cache", "dcfs",
                                       "claude-usage.lock"), "a") as guard:
                    fcntl.flock(guard, fcntl.LOCK_EX | fcntl.LOCK_NB)

    def test_lock_spans_fork_and_reaping_and_is_released(self):
        with tempfile.TemporaryDirectory() as home:
            result = subprocess.run(
                [sys.executable, __file__, "--reader-worker"],
                env=dict(os.environ, HOME=home,
                         PYTHONPATH=os.path.dirname(claude_usage.__file__)),
                capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("Current session 12%", result.stdout)
            with open(os.path.join(home, ".cache", "dcfs",
                                   "claude-usage.lock"), "a") as guard:
                fcntl.flock(guard, fcntl.LOCK_EX | fcntl.LOCK_NB)


def reader_worker():
    """Exercises main with an isolated HOME, not a new API."""
    lock = os.path.join(os.environ["HOME"], ".cache", "dcfs",
                        "claude-usage.lock")
    real_flock = fcntl.flock

    def flock(fd, operation):
        if operation == fcntl.LOCK_EX:
            print("locking", file=sys.stderr, flush=True)
            if os.environ.get("SKIP_USAGE_LOCK"):
                return None
        return real_flock(fd, operation)

    def record(event):
        if os.environ.get("READER_EVENTS"):
            with open(os.environ["READER_EVENTS"], "a",
                      encoding="utf-8") as events:
                events.write(f"{os.environ['READER_NAME']} {event}\n")

    def check_locked():
        if not os.path.exists(lock):
            raise AssertionError("reader forked without the usage lock")
        with open(lock, "a") as guard:
            try:
                real_flock(guard, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                return
        raise AssertionError("reader lifetime is not locked")

    def fork():
        check_locked()
        record("fork")
        print("fork", file=sys.stderr, flush=True)
        return 123, 456

    def waitpid(pid, flags):
        check_locked()
        if os.environ.get("READER_NAME") == "first":
            if sys.stdin.readline() != "cleanup\n":
                raise AssertionError("parent did not authorize cleanup")
        record("reap")
        return pid, 0

    def close(fd):
        check_locked()
        record("close")

    with (mock.patch.object(claude_usage.fcntl, "flock", side_effect=flock),
          mock.patch.object(claude_usage.pty, "fork", side_effect=fork),
          mock.patch.object(claude_usage, "read_for",
                            return_value=b"Try" + FIXTURE),
          mock.patch.object(claude_usage.os, "write"),
          mock.patch.object(claude_usage.os, "kill"),
          mock.patch.object(claude_usage.os, "waitpid", side_effect=waitpid),
          mock.patch.object(claude_usage.os, "close", side_effect=close)):
        return claude_usage.main(["--claude", sys.executable])


if __name__ == "__main__":
    if sys.argv[1:] == ["--reader-worker"]:
        sys.exit(reader_worker())
    unittest.main()
