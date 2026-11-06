# SPDX-License-Identifier: MIT
"""Tests for cron_install: a fake `crontab` program keeps its table in a
file under a temporary directory; the real crontab is never touched."""

import io
import os
import stat
import tempfile
import unittest

import cron_install

TABLE = (
    "# comment lines and blank lines are ignored\n"
    "\n"
    "sweeps-weekly\t30 1 * * 5\tpython3 -I tools/agents/sweeps.py weekly"
    "\tsweeps.cron.log\n"
    "check\t41 */2 * * *\tpython3 -I tools/agents/x.py \"50%\"\tx.log\n")

FAKE_CRONTAB = """#!/usr/bin/env python3
import os, sys
store = os.environ["FAKE_CRONTAB_STORE"]
if sys.argv[1] == "-l":
    if not os.path.exists(store):
        sys.stderr.write("no crontab for test\\n")
        sys.exit(1)
    sys.stdout.write(open(store).read())
else:
    open(store, "w").write(sys.stdin.read())
"""

FAILING_CRONTAB = """#!/usr/bin/env python3
import sys
sys.exit(1 if sys.argv[1] == "-l" else 3)
"""


class CronInstallTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        root = self.dir.name
        self.store = os.path.join(root, "store")
        self.table = os.path.join(root, "cron.tsv")
        self.crontab = os.path.join(root, "crontab")
        with open(self.table, "w", encoding="utf-8") as f:
            f.write(TABLE)
        with open(self.crontab, "w", encoding="utf-8") as f:
            f.write(FAKE_CRONTAB)
        os.chmod(self.crontab, os.stat(self.crontab).st_mode | stat.S_IXUSR)
        os.environ["FAKE_CRONTAB_STORE"] = self.store
        self.addCleanup(os.environ.pop, "FAKE_CRONTAB_STORE", None)

    def run_main(self, *flags):
        out = io.StringIO()
        err = io.StringIO()
        status = cron_install.main(
            ["--table", self.table, "--repo", "/repo", "--home", "/home/u",
             "--crontab", self.crontab, *flags], out, err)
        return status, out.getvalue(), err.getvalue()

    def stored(self):
        with open(self.store, encoding="utf-8") as f:
            return f.read()

    def seed(self, text):
        with open(self.store, "w", encoding="utf-8") as f:
            f.write(text)

    def test_installs_every_row_into_an_empty_crontab(self):
        status, _, _ = self.run_main()
        self.assertEqual(status, 0)
        lines = self.stored().splitlines()
        self.assertEqual(lines[0], (
            "30 1 * * 5 cd /repo && PATH=/home/u/.local/bin:"
            "/home/u/.npm-packages/bin:/usr/local/bin:/usr/bin:/bin "
            "python3 -I tools/agents/sweeps.py weekly "
            ">> /home/u/.cache/dcfs/sweeps.cron.log 2>&1"
            "  # dcfs-cron: sweeps-weekly"))
        self.assertEqual(len(lines), 2)

    def test_percent_is_escaped_for_cron(self):
        self.run_main()
        self.assertIn('"50\\%"', self.stored())

    def test_second_run_changes_nothing(self):
        self.run_main()
        first = self.stored()
        status, out, _ = self.run_main()
        self.assertEqual(status, 0)
        self.assertEqual(self.stored(), first)
        self.assertIn("already installed", out)

    def test_other_lines_are_kept_and_a_stale_managed_line_replaced(self):
        self.seed("MAILTO=u\n0 0 * * * /somewhere/else.sh\n"
                  "1 1 * * * old  # dcfs-cron: sweeps-weekly\n"
                  "2 2 * * * gone  # dcfs-cron: removed-from-table\n")
        self.run_main()
        text = self.stored()
        self.assertIn("MAILTO=u\n0 0 * * * /somewhere/else.sh\n", text)
        self.assertNotIn("old", text)
        self.assertNotIn("removed-from-table", text)
        self.assertEqual(text.count("# dcfs-cron: sweeps-weekly"), 1)

    def test_dry_run_prints_and_writes_nothing(self):
        status, out, _ = self.run_main("--dry-run")
        self.assertEqual(status, 0)
        self.assertIn("# dcfs-cron: check", out)
        self.assertFalse(os.path.exists(self.store))

    def test_check_fails_when_the_crontab_differs_and_passes_after(self):
        status, _, err = self.run_main("--check")
        self.assertEqual(status, 1)
        self.assertIn("differs", err)
        self.run_main()
        status, _, _ = self.run_main("--check")
        self.assertEqual(status, 0)

    def test_an_unmanaged_copy_of_a_command_is_a_conflict(self):
        self.seed("30 1 * * 5 cd /r && python3 -I tools/agents/sweeps.py "
                  "weekly >> /tmp/l 2>&1\n")
        status, _, err = self.run_main()
        self.assertEqual(status, 1)
        self.assertIn("sweeps-weekly", err)
        self.assertIn("unmanaged", err)
        self.assertNotIn("dcfs-cron", self.stored())

    def test_a_bad_table_is_refused_with_its_line_number(self):
        for text, fragment in (
                ("a\t* * * *\tcmd\tlog\n", "table:1: schedule"),
                ("a\t* * * * *\tcmd\n", "table:1: 4 fields"),
                ("a\t* * * * *\tc\tl\na\t* * * * *\tc\tl\n",
                 "table:2: duplicate name a"),
                ("a b\t* * * * *\tc\tl\n", "table:1: name"),
                ("a\t* * * * *\tc\t/abs/l\n", "table:1: log")):
            with open(self.table, "w", encoding="utf-8") as f:
                f.write(text)
            status, _, err = self.run_main()
            self.assertEqual(status, 1, text)
            self.assertIn(fragment, err)

    def test_a_missing_table_is_an_error(self):
        os.remove(self.table)
        status, _, err = self.run_main()
        self.assertEqual(status, 1)
        self.assertIn("cannot read", err)

    def test_a_crontab_that_cannot_be_written_is_an_error(self):
        with open(self.crontab, "w", encoding="utf-8") as f:
            f.write(FAILING_CRONTAB)
        status, _, err = self.run_main()
        self.assertEqual(status, 1)
        self.assertIn("crontab", err)

    def test_the_checked_in_table_is_valid(self):
        here = os.path.dirname(os.path.abspath(cron_install.__file__))
        with open(os.path.join(here, "cron.tsv"), encoding="utf-8") as f:
            rows = cron_install.parse_table(f.read())
        self.assertGreaterEqual(len(rows), 3)
        for row in rows:
            self.assertTrue(row.command.startswith("python3 -I tools/"))


if __name__ == "__main__":
    unittest.main()
