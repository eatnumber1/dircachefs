# SPDX-License-Identifier: MIT
"""Tests for tell: a foreman's name to its inbox, from the table of
docs/plan/efforts/README.md."""

import io
import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import foreman_session
import tell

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
        # Stands for wake_orchestrator.py: records its argument and which
        # of the foreman's routing variables it was started with.
        self.wake_log = os.path.join(temp.name, "wake.log")
        self.wake_script = os.path.join(temp.name, "fake_wake.py")
        with open(self.wake_script, "w", encoding="utf-8") as f:
            f.write("import json, os, sys\n"
                    "open(%r, 'a').write(json.dumps([sys.argv[1:], [k for k in"
                    " ('DCFS_DISPATCHER', 'DCFS_DISPATCHER_STATE', 'KEEP') if"
                    " k in os.environ]]) + '\\n')\n"
                    "sys.exit(int(os.environ.get('WAKE_EXIT', '0')))\n"
                    % self.wake_log)

    def tell(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = tell.main(
            ["--efforts", self.efforts, "--state-dir", self.state,
             "--session-cmd", "%s %s" % (sys.executable, self.script), *argv],
            out, err)
        return code, out.getvalue(), err.getvalue()

    def tell_main(self, environ, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = tell.main(
            ["--efforts", self.efforts, "--state-dir", self.state,
             "--session-cmd", "%s %s" % (sys.executable, self.script),
             "--wake-cmd", "%s %s" % (sys.executable, self.wake_script),
             *argv], out, err, environ)
        return code, out.getvalue(), err.getvalue()

    def wake_calls(self):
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

    # F972 (Main 516, 531): "Main" is no foreman and has no session file; its
    # inbox is wake_orchestrator.py's switch route. A foreman's own turn has
    # DCFS_DISPATCHER set to the foreman's session, so the route is chosen by
    # taking the foreman's variables out of the environment.
    FOREMAN = {"DCFS_DISPATCHER": "claude abc opus", "KEEP": "1",
               "DCFS_DISPATCHER_STATE": "/x/foreman-20.session.json"}

    def test_main_goes_to_the_switch_route_with_the_senders_name(self):
        code, out, err = self.tell_main(self.FOREMAN, "Main", "ready")

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(self.calls(), [])
        self.assertEqual(self.wake_calls(), [
            [["Erlang (foreman-20) to Main: ready"], ["KEEP"]]])

    def test_main_is_matched_in_any_case(self):
        self.assertEqual(self.tell_main({}, " mAIN", "hi")[0], 0)
        self.assertEqual(len(self.wake_calls()), 1)

    def test_a_sender_the_roster_does_not_name_is_unknown(self):
        for environ in ({}, {"DCFS_DISPATCHER_STATE":
                                "/x/foreman-99.session.json"},
                        {"DCFS_DISPATCHER_STATE": "/x/other.json"}):
            self.assertEqual(self.tell_main(environ, "Main", "hi")[0], 0)
        self.assertEqual([call[0] for call in self.wake_calls()],
                         [["unknown to Main: hi"]] * 3)

    def test_a_failed_delivery_says_the_message_was_kept(self):
        code, _, err = self.tell_main(
            {"WAKE_EXIT": str(tell.WAKE_KEPT_EXIT)}, "Main", "hi")

        self.assertEqual(code, tell.WAKE_KEPT_EXIT)
        self.assertIn("was kept", err)
        self.assertIn("next", err)

    def test_a_failure_before_the_message_is_kept_does_not_say_kept(self):
        code, _, err = self.tell_main({"WAKE_EXIT": "1"}, "Main", "hi")

        self.assertEqual(code, 1)
        self.assertNotIn("was kept", err)
        self.assertIn("may not have been kept", err)
        self.assertIn("turn text", err)

    def test_the_sender_may_be_named_for_a_caller_that_is_no_foreman(self):
        self.assertEqual(
            self.tell_main({}, "--from", "deferred sweep", "Main", "idle")[0],
            0)
        self.assertEqual(self.wake_calls()[0][0],
                         ["deferred sweep to Main: idle"])

    def test_main_needs_no_roster(self):
        os.unlink(self.efforts)
        self.assertEqual(self.tell_main({}, "Main", "hi")[0], 0)
        self.assertEqual(self.wake_calls()[0][0], ["unknown to Main: hi"])

    def test_an_unreadable_table_is_no_answer(self):
        os.unlink(self.efforts)

        code, out, err = self.tell("Hopper", "hi")

        self.assertEqual(code, 2)
        self.assertEqual(self.calls(), [])


if __name__ == "__main__":
    unittest.main()
