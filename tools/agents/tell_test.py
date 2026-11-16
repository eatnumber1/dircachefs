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

    def tell(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = tell.main(
            ["--efforts", self.efforts, "--state-dir", self.state,
             "--session-cmd", "%s %s" % (sys.executable, self.script), *argv],
            out, err)
        return code, out.getvalue(), err.getvalue()

    def calls(self):
        if not os.path.exists(self.log):
            return []
        with open(self.log, encoding="utf-8") as f:
            return [line.strip() for line in f]

    def test_the_foremen_are_the_rows_of_the_first_table(self):
        self.assertEqual(
            tell.foremen(README),
            {"hopper": 5, "lamport": 11, "milner": 12})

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
        # F995: the message's work, and the runs its turn starts, carry an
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

    def test_an_unreadable_table_is_no_answer(self):
        os.unlink(self.efforts)

        code, out, err = self.tell("Hopper", "hi")

        self.assertEqual(code, 2)
        self.assertEqual(self.calls(), [])


if __name__ == "__main__":
    unittest.main()
