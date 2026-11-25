# SPDX-License-Identifier: MIT
"""Tests for tell: a foreman's name to its inbox, from the table of
docs/plan/efforts/README.md."""

import contextlib
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import foreman_session
import tell
import wake_orchestrator

README = """# Efforts and backlogs

| Effort | Foreman |
|---|---|
| tooling | Hopper (was foreman-5) |
| observability | Lamport (was foreman-11) |
| dedup | Milner (was foreman-12; starts after 2026-11-06) |
| inbox | Erlang (foreman-20) |

## Backlogs (no foreman yet)

| Backlog | Note |
|---|---|
| product | none until the product moratorium (F297) exits with the P6 trial |
"""


class TellTest(unittest.TestCase):

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.efforts = os.path.join(temp.name, "README.md")
        with open(self.efforts, "w", encoding="utf-8") as f:
            f.write(README)
        self.log = os.path.join(temp.name, "calls.log")
        self.script = os.path.join(temp.name, "fake_session.py")
        with open(self.script, "w", encoding="utf-8") as f:
            f.write("import json, sys\n"
                    "open(%r, 'a').write(json.dumps(sys.argv[1:]) + '\\n')\n"
                    % self.log)
        self.state = os.path.join(temp.name, "state")
        # Stands for Main's drainer (wake_orchestrator.py --drain-fd): records
        # its arguments and which of the foreman's routing variables it was
        # started with, then blocks on a FIFO until the test releases it, a
        # send that has not ended.
        self.wake_log = os.path.join(temp.name, "wake.log")
        self.fifo = os.path.join(temp.name, "release")
        os.mkfifo(self.fifo)
        self.wake_script = os.path.join(temp.name, "fake_wake.py")
        with open(self.wake_script, "w", encoding="utf-8") as f:
            f.write("import json, os, sys\n"
                    "open(%r, 'a').write(json.dumps([sys.argv[1:], [k for k in"
                    " ('DCFS_DISPATCHER', 'DCFS_DISPATCHER_STATE', 'KEEP') if"
                    " k in os.environ]]) + '\\n')\n"
                    "open(%r).read()\n" % (self.wake_log, self.fifo))
        # The drainers tell started: real children, released and reaped at
        # the end of each test.
        self.drainers = []
        self.streams = []
        self.addCleanup(self.release_drainers)

    def tell(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = tell.main(
            ["--efforts", self.efforts, "--state-dir", self.state,
             "--session-cmd", "%s %s" % (sys.executable, self.script), *argv],
            out, err)
        return code, out.getvalue(), err.getvalue()

    def popen(self, argv, **kwargs):
        """subprocess.Popen, recording each drainer and how it was started.
        A wait on it with a bound is a TypeError: no `timeout`. The file
        behind each standard stream given as a descriptor is read now, while
        the caller still holds it open (man 5 proc, /proc/pid/fd), into
        self.streams."""
        self.streams.append({
            stream: os.readlink(f"/proc/self/fd/{kwargs[stream]}")
            for stream in ("stdin", "stdout", "stderr")
            if isinstance(kwargs.get(stream), int) and kwargs[stream] >= 0})
        child = subprocess.Popen(argv, **kwargs)
        self.drainers.append((child, kwargs))
        return child

    def release_drainers(self):
        for child, _ in self.drainers:
            if child.poll() is None:
                # Opening the FIFO to write waits for the drainer to open it
                # to read (man 7 fifo: "opening the FIFO blocks until the
                # other end is opened also"); closing it ends that read with
                # end-of-file (man 7 pipe).
                with open(self.fifo, "w"):
                    pass
            child.wait()

    def tell_main(self, environ, *argv, popen=None):
        out, err = io.StringIO(), io.StringIO()
        code = tell.main(
            ["--efforts", self.efforts, "--state-dir", self.state,
             "--session-cmd", "%s %s" % (sys.executable, self.script),
             "--wake-cmd", "%s %s" % (sys.executable, self.wake_script),
             *argv], out, err, environ, popen=popen or self.popen)
        return code, out.getvalue(), err.getvalue()

    def queued(self):
        """The texts of Main's inbox, in order (main.inbox/ in the state
        directory, beside the wake log)."""
        inbox = os.path.join(self.state, "main.inbox")
        if not os.path.isdir(inbox):
            return []
        texts = []
        for name in sorted(os.listdir(inbox)):
            with open(os.path.join(inbox, name), encoding="utf-8") as f:
                texts.append(f.read())
        return texts

    def wake_calls(self):
        """What each drainer recorded, once all are released."""
        self.release_drainers()
        if not os.path.exists(self.wake_log):
            return []
        with open(self.wake_log, encoding="utf-8") as f:
            return [json.loads(line) for line in f]

    def calls(self):
        if not os.path.exists(self.log):
            return []
        with open(self.log, encoding="utf-8") as f:
            return [line.strip() for line in f]

    def test_the_foremen_are_the_rows_of_the_first_table(self):
        self.assertEqual(
            tell.foremen(README),
            {"hopper": 5, "lamport": 11, "milner": 12, "erlang": 20})

    def test_a_foreman_session_basename_gives_its_foreman_number(self):
        self.assertEqual(tell.foreman_number("foreman-11.session.json"),
                         "11")

    def test_a_basename_without_a_foreman_number_gives_none(self):
        self.assertIsNone(tell.foreman_number("the-session.json"))

    def test_a_name_queues_the_message_in_that_foremans_session(self):
        code, out, err = self.tell("Lamport", "please look at F430")

        self.assertEqual((code, err), (0, ""))
        call, = self.calls()
        self.assertEqual(
            call, '["%s/foreman-11.session.json", "--", '
            '"please look at F430"]' % self.state)

    def test_deciding_is_passed_on_before_the_message(self):
        # A land order, a verdict or a gate grant must pass admission as a
        # deciding job, or a refusal defers it and the land stalls (F531).
        self.assertEqual(
            self.tell("Lamport", "--deciding", "land X")[0], 0)
        call, = self.calls()
        self.assertEqual(
            call, '["--deciding", "%s/foreman-11.session.json", "--", '
            '"land X"]' % self.state)
        parsed = foreman_session.parse_args(json.loads(call))
        self.assertEqual((parsed.deciding, parsed.message),
                         (True, "land X"))

    def test_outage_names_its_row_in_a_work_claim(self):
        # F998: the message's work, and the runs its turn starts, carry an
        # outage claim, which admission exempts from the burn controls while
        # the row is open.
        self.assertEqual(
            self.tell("Lamport", "--outage", "F995", "fix it")[0], 0)
        call, = self.calls()
        parsed = foreman_session.parse_args(json.loads(call))
        self.assertEqual(parsed.message, "fix it")
        self.assertEqual(json.loads(parsed.work_claims),
                         [{"owner": "outage:F995", "priority": 1,
                           "outage": "F995"}])

    def test_outage_scope_is_written_into_the_claim(self):
        # F1107: a coordinator-scoped outage covers every run of the turn.
        for scope in ("row", "coordinator"):
            with self.subTest(scope=scope):
                self.assertEqual(self.tell(
                    "Lamport", "--outage", "F995", "--outage-scope", scope,
                    "fix it")[0], 0)
                parsed = foreman_session.parse_args(
                    json.loads(self.calls()[-1]))
                self.assertEqual(
                    json.loads(parsed.work_claims)[0]["scope"], scope)

    def test_outage_scope_needs_an_outage_and_a_known_scope(self):
        for argv, why in (
                (("--outage-scope", "coordinator"), "needs --outage"),
                (("--outage", "F995", "--outage-scope", "lane"),
                 "invalid choice")):
            with self.subTest(argv=argv):
                err = io.StringIO()
                with contextlib.redirect_stderr(err), \
                        self.assertRaises(SystemExit):
                    self.tell("Lamport", *argv, "fix it")
                self.assertIn(why, err.getvalue())
                self.assertEqual(self.calls(), [])

    def test_outage_must_name_a_row(self):
        code, _, err = self.tell("Lamport", "--outage", "soon", "fix it")
        self.assertEqual(code, 2)
        self.assertIn("F", err)
        self.assertEqual(self.calls(), [])

    def test_the_old_number_names_the_foreman_too(self):
        self.assertEqual(self.tell("foreman-5", "hi")[0], 0)
        self.assertIn("foreman-5.session.json", self.calls()[0])

    def test_an_unknown_name_is_refused_and_the_valid_ones_listed(self):
        code, out, err = self.tell("Nobody", "hi")

        self.assertEqual(code, 2)
        self.assertEqual(self.calls(), [])
        for name in ("Hopper", "Lamport", "Milner"):
            self.assertIn(name, err)

    def test_a_failed_send_fails_the_tell(self):
        with open(self.script, "w", encoding="utf-8") as f:
            f.write("import sys\nsys.exit(3)\n")

        self.assertEqual(self.tell("Hopper", "hi")[0], 3)

    def test_a_message_that_starts_with_a_dash_is_queued_whole(self):
        self.assertEqual(self.tell("Hopper", "--", "-h")[0], 0)
        self.assertIn('"--", "-h"]', self.calls()[0])

    def test_every_row_of_the_real_table_is_reachable(self):
        with open(tell.DEFAULT_EFFORTS, encoding="utf-8") as f:
            text = f.read()
        table = tell.foremen(text)
        rows = [line for line in text.splitlines()
                if line.startswith("|") and "foreman-" in line]
        self.assertEqual(len(table), len(rows))
        self.assertIn("church", table)

    def test_an_interactive_foreman_is_refused_and_nothing_is_queued(self):
        os.makedirs(self.state)
        with open(os.path.join(self.state, "foreman-5.session.json"), "w",
                  encoding="utf-8") as f:
            f.write('{"mode": "interactive"}')

        code, _, err = self.tell("Hopper", "hi")

        self.assertEqual(code, 2)
        self.assertIn("SendMessage", err)
        self.assertEqual(self.calls(), [])

    # F972 (Main 516, 531, 657): "Main" is no foreman and has no session
    # file; the message is queued in Main's inbox and tell returns, and a
    # drainer, started if none holds the lock, sends it through
    # wake_orchestrator.py's switch route. A foreman's own turn has
    # DCFS_DISPATCHER set to the foreman's session, so the drainer starts
    # without the foreman's variables.
    FOREMAN = {"DCFS_DISPATCHER": "claude abc opus", "KEEP": "1",
               "DCFS_DISPATCHER_STATE": "/x/foreman-20.session.json"}

    def test_main_goes_to_the_switch_route_with_the_senders_name(self):
        code, out, err = self.tell_main(self.FOREMAN, "Main", "ready")

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(self.calls(), [])
        self.assertEqual(self.queued(),
                         ["Erlang (foreman-20) to Main: ready"])
        (argv, environ), = self.wake_calls()
        self.assertEqual(argv[0], "--drain-fd")
        self.assertEqual(argv[2:], ["--log", os.path.join(
            self.state, os.path.basename(wake_orchestrator.DEFAULT_LOG))])
        self.assertEqual(environ, ["KEEP"])

    def test_main_returns_queued_while_the_drainers_send_never_ends(self):
        # Main 657, 658: tell waits on nothing, so it needs no bound. The
        # drainer blocks until the test releases it, after tell returned.
        code, _, err = self.tell_main({}, "Main", "hi")

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(self.queued(), ["unknown to Main: hi"])
        (child, kwargs), = self.drainers
        self.assertIsNone(child.poll())
        self.assertTrue(kwargs["start_new_session"])
        self.assertEqual(kwargs["stdin"], subprocess.DEVNULL)
        # The drainer's output goes to main.drain.log beside main.inbox/, as
        # a foreman drainer's goes to STATE.drain.log
        # (foreman_session.start_drainer): a usage error or a crash in the
        # drainer leaves a trace.
        drain_log = os.path.join(self.state, "main.drain.log")
        self.assertEqual(self.streams, [
            {"stdout": drain_log, "stderr": drain_log}])
        self.assertNotIn("timeout", kwargs)

    def test_main_is_matched_in_any_case(self):
        self.assertEqual(self.tell_main({}, " mAIN", "hi")[0], 0)
        self.assertEqual(len(self.wake_calls()), 1)

    def test_a_sender_the_roster_does_not_name_is_unknown(self):
        for environ in ({}, {"DCFS_DISPATCHER_STATE":
                                "/x/foreman-99.session.json"},
                        {"DCFS_DISPATCHER_STATE": "/x/other.json"}):
            self.assertEqual(self.tell_main(environ, "Main", "hi")[0], 0)
        self.assertEqual(self.queued(), ["unknown to Main: hi"] * 3)
        # The first drainer still holds the lock: the others start none.
        self.assertEqual(len(self.wake_calls()), 1)

    def test_a_message_that_cannot_be_queued_fails_the_tell(self):
        with open(self.state, "w", encoding="utf-8"):
            pass

        code, _, err = self.tell_main({}, "Main", "hi")

        self.assertEqual(code, 1)
        self.assertIn("turn text", err)
        self.assertEqual(self.drainers, [])

    def test_a_drainer_that_cannot_start_leaves_the_message_queued(self):
        def fails(argv, **kwargs):
            raise OSError("no python")

        code, _, err = self.tell_main({}, "Main", "hi", popen=fails)

        self.assertEqual(code, 0)
        self.assertIn("no drainer started", err)
        self.assertEqual(self.queued(), ["unknown to Main: hi"])

    def test_main_without_a_message_is_a_sweep(self):
        # Nothing waits: no drainer.
        self.assertEqual(self.tell_main({}, "Main")[0], 0)
        self.assertEqual(self.drainers, [])

        def fails(argv, **kwargs):
            raise OSError("no python")

        self.tell_main({}, "Main", "hi", popen=fails)
        # A message waits and no drainer holds the lock: the sweep starts
        # one, and queues nothing.
        self.assertEqual(self.tell_main({}, "Main")[0], 0)
        self.assertEqual(len(self.drainers), 1)
        self.assertEqual(self.queued(), ["unknown to Main: hi"])

    def test_a_foreman_still_needs_a_message(self):
        code, _, err = self.tell("Hopper")

        self.assertEqual(code, 2)
        self.assertEqual(self.calls(), [])

    def test_mains_inbox_is_beside_the_wake_log(self):
        self.assertEqual(os.path.expanduser(tell.DEFAULT_STATE_DIR),
                         os.path.dirname(os.path.expanduser(
                             wake_orchestrator.DEFAULT_LOG)))

    def test_the_sender_may_be_named_for_a_caller_that_is_no_foreman(self):
        self.assertEqual(
            self.tell_main({}, "--from", "deferred sweep", "Main", "idle")[0],
            0)
        self.assertEqual(self.queued(), ["deferred sweep to Main: idle"])

    def test_main_needs_no_roster(self):
        os.unlink(self.efforts)
        self.assertEqual(self.tell_main({}, "Main", "hi")[0], 0)
        self.assertEqual(self.queued(), ["unknown to Main: hi"])

    def test_an_unreadable_table_is_no_answer(self):
        os.unlink(self.efforts)

        code, out, err = self.tell("Hopper", "hi")

        self.assertEqual(code, 2)
        self.assertEqual(self.calls(), [])


if __name__ == "__main__":
    unittest.main()
