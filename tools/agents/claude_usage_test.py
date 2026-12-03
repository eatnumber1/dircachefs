# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for panel parsing, finding claude, and serialized PTY lifetimes."""

import codecs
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

# The recorded capture's path, from the py_test's $(location) argument (the
# command line, see the main block below).
RECORDED_CAPTURE = None
# The second recording (2.1.309 after its /usage panel changed), likewise.
RECORDED_CAPTURE_B = None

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


class RecordedCaptureTest(unittest.TestCase):
    """testdata/claude_usage_2_1_309.txt is claude 2.1.309's own output.

    It was recorded on 2026-10-26 by driving the real CLI as read_panel does
    (prompt, then /usage, until panel_done). That CLI spaces the panel with
    cursor-column moves (ESC [ n G) as well as cursor-forward moves.
    """

    def capture(self):
        # Stored as ASCII (no binary blobs in the repository): every byte
        # outside printable ASCII is a \xNN escape, with a line break after
        # each \r\r\n. Python's codecs documentation lists "unicode_escape"
        # among the standard encodings as the contents of a Unicode literal,
        # decoded from Latin-1 source: \xe2 gives U+00E2, so encoding the
        # result as Latin-1 gives back the recorded byte.
        # https://docs.python.org/3/library/codecs.html#python-specific-encodings
        with open(RECORDED_CAPTURE, "rb") as f:
            text = codecs.decode(f.read().replace(b"\n", b""), "unicode_escape")
        return text.encode("latin-1")

    def test_cursor_column_becomes_a_space(self):
        text = claude_usage.clean(b"Current\x1b[11Gsession\x1b[22m")
        self.assertEqual(text, "Current session")

    def test_the_panel_keeps_its_words_apart(self):
        panel = claude_usage.extract_panel(claude_usage.clean(self.capture()))
        lines = panel.splitlines()
        self.assertIn("Current session", lines)
        self.assertIn("Current week (all models)", lines)
        self.assertIn("Resets 12:19pm (America/Los_Angeles)", lines)
        self.assertIn("Resets Oct 30, 12:59am (America/Los_Angeles)", lines)
        self.assertTrue(any(line.endswith("66% used") for line in lines))


class ChangedPanelCaptureTest(unittest.TestCase):
    """testdata/claude_usage_2_1_309_b.txt is the same CLI version after its
    /usage panel changed (recorded on the evening of 2026-10-31, Pacific time,
    by the same driver): it opens with a "Session" block of costs and has no
    "Current session" line, then the all-models week, a per-model week
    ("Current week (Fable)") and "Usage credits". The week block is as
    before.
    """

    def capture(self):
        with open(RECORDED_CAPTURE_B, "rb") as f:
            text = codecs.decode(f.read().replace(b"\n", b""), "unicode_escape")
        return text.encode("latin-1")

    def panel(self):
        return claude_usage.extract_panel(claude_usage.clean(self.capture()))

    def test_the_panel_is_found_without_a_current_session_line(self):
        self.assertIsNotNone(self.panel())

    def test_the_all_models_week_is_in_it(self):
        lines = self.panel().splitlines()
        self.assertIn("Current week (all models)", lines)
        self.assertTrue(any(line.endswith("38% used") for line in lines))
        self.assertIn("Resets Nov 6, 12am (America/Los_Angeles)", lines)

    def test_the_panel_starts_at_the_week_not_at_the_session_costs(self):
        lines = self.panel().splitlines()
        self.assertEqual(lines[0], "Current week (all models)")
        self.assertNotIn("Total cost", self.panel())


class PanelDoneTest(unittest.TestCase):

    def test_every_degenerate_input(self):
        footer = b"What's contributing to your limits usage?\r\n"
        header = b"Current week (all models)\r\n 38% used\r\n"
        for name, buf, done in (
            ("empty", b"", False),
            ("header only", header, False),
            ("footer only", footer, False),
            ("footer then header", footer + header, False),
            ("header then footer", header + footer, True),
            ("old layout", FIXTURE, True),
            ("changed layout", CHANGED, True),
            ("a redraw", header + footer + header + footer, True),
        ):
            with self.subTest(name):
                self.assertEqual(claude_usage.panel_done(buf), done)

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

    # The changed panel (no session line), as drawn text.
    WEEK = "Current week (all models)\n 38% used\nResets Nov 6, 12am\n"
    FABLE = "Current week (Fable)\n 0% used\nResets Nov 6, 12am\n"
    FOOTER = "What's contributing to your limits usage?\n"

    def test_a_per_model_week_alone_is_no_panel(self):
        self.assertIsNone(
            claude_usage.extract_panel(self.FABLE + self.FOOTER))

    def test_a_per_model_week_before_the_all_models_week_is_skipped(self):
        panel = claude_usage.extract_panel(
            self.FABLE + self.WEEK + self.FOOTER)
        self.assertTrue(panel.startswith("Current week (all models)"))

    def test_a_second_draw_of_the_changed_panel_is_one_panel(self):
        text = self.WEEK + self.FOOTER + self.WEEK + self.FOOTER
        self.assertEqual(
            claude_usage.extract_panel(text).count("Current week (all"), 1)

    def test_a_week_after_the_footer_is_no_panel(self):
        self.assertIsNone(
            claude_usage.extract_panel(self.FOOTER + self.WEEK))

    def test_none_without_the_header_before_the_footer(self):
        self.assertIsNone(
            claude_usage.extract_panel("What's contributing\nCurrent session")
        )


class TrustTest(unittest.TestCase):
    """A checkout claude has not been told to trust shows a dialog, not /usage.

    foreman runs this tool from a lane, which claude has never trusted, so
    the default directory is HOME, which the person has.
    """

    def test_the_default_directory_is_home_not_the_current_one(self):
        with mock.patch.dict(os.environ, {"HOME": "/home/someone"}):
            self.assertEqual(claude_usage.parse_args([]).cwd, "/home/someone")

    def test_a_trust_dialog_is_named_not_reported_as_a_missing_panel(self):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            code = claude_usage.main(
                ["--cwd", "/some/lane", "--claude", sys.executable],
                operations=FakeReaderOperations("untrusted"),
            )
        self.assertEqual(code, 1)
        self.assertEqual(
            err.getvalue(),
            "claude_usage: claude does not trust /some/lane (it showed its "
            "trust dialog); run it there once and accept, or pass --cwd\n",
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
                            # readline may buffer traceback text that
                            # communicate's pipe reads would skip.
                            error = reader.stderr.read()
                            reader.wait()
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
            operations = FakeReaderOperations()
            with contextlib.redirect_stderr(error):
                code = claude_usage.main(
                    ["--claude", sys.executable], environ={"HOME": home},
                    operations=operations)
            self.assertEqual(code, 1)
            self.assertEqual(operations.events, [])
            self.assertIn("claude_usage:", error.getvalue())

    def test_fork_failure_releases_lock(self):
        with tempfile.TemporaryDirectory() as home:
            operations = FakeReaderOperations("fork")
            with contextlib.redirect_stderr(io.StringIO()) as error:
                code = claude_usage.main(
                    ["--claude", sys.executable], environ={"HOME": home},
                    operations=operations)
            self.assertEqual(code, 1)
            self.assertIn("fork failed", error.getvalue())
            with open(os.path.join(home, ".cache", "dcfs",
                                   "claude-usage.lock"), "a") as guard:
                fcntl.flock(guard, fcntl.LOCK_EX | fcntl.LOCK_NB)

    def test_open_and_lock_failures_refuse_without_forking(self):
        for target in ("open", "flock"):
            with (self.subTest(target=target),
                  tempfile.TemporaryDirectory() as home):
                error = io.StringIO()
                operations = FakeReaderOperations(target)
                with contextlib.redirect_stderr(error):
                    code = claude_usage.main(
                        ["--claude", sys.executable], environ={"HOME": home},
                        operations=operations)
                self.assertEqual(code, 1)
                self.assertEqual(operations.events, [])
                self.assertIn("lock failed", error.getvalue())

    def test_panel_and_cleanup_failures_release_lock(self):
        for failure in ("missing-panel", "read", "reap", "already-exited"):
            with (self.subTest(failure=failure),
                  tempfile.TemporaryDirectory() as home):
                error = io.StringIO()
                operations = FakeReaderOperations(failure)
                with contextlib.redirect_stderr(error):
                    code = claude_usage.main(
                        ["--claude", sys.executable], environ={"HOME": home},
                        operations=operations)
                    self.assertEqual(code, 1)
                    self.assertEqual(operations.events,
                                     ["fork", ("reap", 123, 0),
                                      ("close", 456)])
                if failure in ("missing-panel", "already-exited"):
                    self.assertIn("usage panel not found", error.getvalue())
                if failure != "read":
                    # The prompt (0.5 s) and the gap (1 s), then the panel's
                    # own deadline, counted from the /usage command.
                    self.assertEqual(operations.now(),
                                     1.5 + claude_usage.DEADLINE)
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


class FakeReaderOperations(claude_usage.ReaderOperations):

    def __init__(self, failure=None):
        self.failure = failure
        self.events = []
        self.elapsed = 0.0

    def now(self):
        return self.elapsed

    def open(self, *args, **kwargs):
        if self.failure == "open":
            raise OSError("lock failed")
        return open(*args, **kwargs)

    def flock(self, guard, operation):
        if self.failure == "flock":
            raise OSError("lock failed")
        return fcntl.flock(guard, operation)

    def fork(self):
        if self.failure == "fork":
            raise OSError("fork failed")
        self.events.append("fork")
        return 123, 456

    def read_for(self, fd, secs, buf):
        self.elapsed += secs
        # The reader's panel deadline must stop reads on the injected clock.
        if self.elapsed > 20 + 1 + claude_usage.DEADLINE:
            raise AssertionError("reader ignored the injected clock")
        if self.failure == "read":
            raise OSError("read failed")
        if self.failure in ("missing-panel", "reap", "already-exited"):
            return b"Try"
        if self.failure == "untrusted":
            return (b"Quick safety check: Is this a project you created "
                    b"or one you trust?")
        return b"Try" + FIXTURE

    def write(self, fd, data):
        pass

    def kill(self, pid, sig):
        if self.failure == "already-exited":
            raise ProcessLookupError()

    def waitpid(self, pid, flags):
        self.events.append(("reap", pid, flags))
        if self.failure == "reap":
            raise OSError("reap failed")
        return pid, 0

    def close(self, fd):
        self.events.append(("close", fd))


class ScriptedOperations(FakeReaderOperations):
    """A claude that draws what the script says, one chunk per read."""

    def __init__(self, *chunks):
        super().__init__()
        self.chunks = list(chunks)

    def read_for(self, fd, secs, buf):
        self.elapsed += secs
        # The prompt wait (20 s), the gap (1 s) and the panel deadline.
        if self.elapsed > 20 + 1 + claude_usage.DEADLINE + 1.0:
            raise AssertionError("reader ignored the injected clock")
        return buf + (self.chunks.pop(0) if self.chunks else b"")


# The changed panel (testdata/claude_usage_2_1_309_b.txt), as plain text.
CHANGED = (b"Session\r\nTotal cost: $0.0000\r\n"
           b"Current week (all models)\r\n 38% used\r\n"
           b"Resets Nov 6, 12am (America/Los_Angeles)\r\n"
           b"What's contributing to your limits usage?\r\n")


class SlowPanelTest(unittest.TestCase):
    """A panel drawn late, in either layout, is waited for; one that never
    completes is named, with what was drawn, not reported as missing."""

    def run_main(self, operations):
        out, err = io.StringIO(), io.StringIO()
        with tempfile.TemporaryDirectory() as home:
            with contextlib.redirect_stdout(out), \
                    contextlib.redirect_stderr(err):
                code = claude_usage.main(
                    ["--claude", sys.executable], environ={"HOME": home},
                    operations=operations)
        return code, out.getvalue(), err.getvalue()

    def test_an_old_panel_drawn_late_is_found(self):
        code, out, _ = self.run_main(ScriptedOperations(
            b"Try", b"", b"", b"", b"", FIXTURE))
        self.assertEqual(code, 0)
        self.assertIn("Current session 12%", out)

    def test_a_changed_panel_drawn_late_is_found(self):
        code, out, _ = self.run_main(ScriptedOperations(
            b"Try", b"", b"", b"", b"", CHANGED))
        self.assertEqual(code, 0)
        self.assertIn("38% used", out)

    def test_a_footer_before_the_header_does_not_end_the_wait(self):
        # The footer's words on the screen before the panel (an earlier
        # draw, the chat) must not end the wait at once.
        code, out, _ = self.run_main(ScriptedOperations(
            b"Try", b"What's contributing to your limits usage?\r\n", b"",
            b"", CHANGED))
        self.assertEqual(code, 0)
        self.assertIn("38% used", out)

    def test_a_panel_that_never_completes_is_named_incomplete(self):
        code, out, err = self.run_main(ScriptedOperations(
            b"Try", b"", b"Current week (all models)\r\n 38%"))
        self.assertEqual(code, 1)
        self.assertEqual(out, "")
        self.assertIn("usage panel incomplete after 60 s", err)
        self.assertIn("38%", err)

    def test_the_panel_deadline_counts_from_the_usage_command(self):
        # The prompt took 15 s and the gap 1 s, so /usage is sent at 16 s; the
        # panel comes 50.5 s after it, 66.5 s after the start: inside the
        # panel's own 60 s counted from /usage, outside 60 s from the start.
        code, out, _ = self.run_main(ScriptedOperations(
            *([b""] * 29), b"Try", b"", *([b""] * 100), CHANGED))
        self.assertEqual(code, 0)
        self.assertIn("38% used", out)

    def test_a_footer_then_a_header_is_named_as_no_footer_after_it(self):
        code, _, err = self.run_main(ScriptedOperations(
            b"Try", b"", b"What's contributing\r\n"
            b"Current week (all models)\r\n 38%"))
        self.assertEqual(code, 1)
        self.assertIn("no footer was drawn after its header", err)

    def test_an_empty_screen_says_nothing_was_drawn(self):
        code, _, err = self.run_main(ScriptedOperations())
        self.assertEqual(code, 1)
        self.assertIn("nothing was drawn", err)
        self.assertNotIn("ended: )", err)

    def test_a_panel_never_drawn_says_so_and_what_was_on_the_screen(self):
        code, _, err = self.run_main(ScriptedOperations(
            b"Try", b"", b"Loading...\r\n"))
        self.assertEqual(code, 1)
        self.assertIn("usage panel not found after 60 s", err)
        self.assertIn("Loading...", err)


def reader_worker():
    """Exercises real exclusion across processes, with a fake PTY lifetime."""
    lock = os.path.join(os.environ["HOME"], ".cache", "dcfs",
                        "claude-usage.lock")
    real_flock = fcntl.flock

    def flock(fd, operation):
        if operation == fcntl.LOCK_EX:
            # Python open() documents new descriptors as non-inheritable:
            # https://docs.python.org/3/library/functions.html#open
            # os.get_inheritable's API docstring describes the descriptor
            # flag queried here:
            # https://docs.python.org/3/library/os.html#os.get_inheritable
            if os.get_inheritable(fd.fileno()):
                raise AssertionError("lock descriptor is inheritable")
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

    operations = FakeReaderOperations()
    operations.flock = flock
    operations.fork = fork
    operations.waitpid = waitpid
    operations.close = close
    return claude_usage.main(["--claude", sys.executable],
                             environ=dict(os.environ), operations=operations)


if __name__ == "__main__":
    if sys.argv[1:] == ["--reader-worker"]:
        sys.exit(reader_worker())
    # unittest.main would read the path as a test name.
    RECORDED_CAPTURE, RECORDED_CAPTURE_B, sys.argv = (
        sys.argv[1], sys.argv[2], sys.argv[:1])
    unittest.main()
