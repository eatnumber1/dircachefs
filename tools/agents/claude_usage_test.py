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
    """Subprocess fixture: exercise main with an isolated HOME, not a new API."""
    lock = os.path.join(os.environ["HOME"], ".cache", "dcfs",
                        "claude-usage.lock")

    def check_locked():
        if not os.path.exists(lock):
            raise AssertionError("reader forked without the usage lock")
        with open(lock, "a") as guard:
            try:
                fcntl.flock(guard, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                return
        raise AssertionError("reader lifetime is not locked")

    def fork():
        check_locked()
        return 123, 456

    def waitpid(pid, flags):
        check_locked()
        return pid, 0

    with (mock.patch.object(claude_usage.pty, "fork", side_effect=fork),
          mock.patch.object(claude_usage, "read_for", return_value=FIXTURE),
          mock.patch.object(claude_usage.os, "write"),
          mock.patch.object(claude_usage.os, "kill"),
          mock.patch.object(claude_usage.os, "waitpid", side_effect=waitpid),
          mock.patch.object(claude_usage.os, "close")):
        return claude_usage.main(["--claude", sys.executable])


if __name__ == "__main__":
    if sys.argv[1:] == ["--reader-worker"]:
        sys.exit(reader_worker())
    unittest.main()
