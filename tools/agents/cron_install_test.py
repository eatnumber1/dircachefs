# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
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
    failure = os.environ.get("FAKE_CRONTAB_L_FAILURE")
    if failure:
        sys.stderr.write(failure + "\\n")
        sys.exit(1)
    if not os.path.exists(store):
        sys.stderr.write("no crontab for test\\n")
        sys.exit(1)
    text = open(store).read()
    counter = store + ".reads"
    reads = int(open(counter).read()) if os.path.exists(counter) else 0
    open(counter, "w").write(str(reads + 1))
    if os.environ.get("FAKE_CRONTAB_CHANGE_ON_READ") == str(reads + 1):
        open(store, "a").write("9 9 * * * someone-else\\n")
    sys.stdout.write(text)
else:
    open(store, "w").write(sys.stdin.read())
"""

UNWRITABLE_CRONTAB = """#!/usr/bin/env python3
import sys
if sys.argv[1] == "-l":
    sys.stderr.write("no crontab for test\\n")
    sys.exit(1)
sys.stderr.write("cannot write the spool\\n")
sys.exit(3)
"""


class CronInstallTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        root = self.dir.name
        self.store = os.path.join(root, "store")
        self.table = os.path.join(root, "cron.tsv")
        self.crontab = os.path.join(root, "crontab")
        self.backups = os.path.join(root, "backups")
        with open(self.table, "w", encoding="utf-8") as f:
            f.write(TABLE)
        with open(self.crontab, "w", encoding="utf-8") as f:
            f.write(FAKE_CRONTAB)
        os.chmod(self.crontab, os.stat(self.crontab).st_mode | stat.S_IXUSR)
        os.environ["FAKE_CRONTAB_STORE"] = self.store
        self.addCleanup(os.environ.pop, "FAKE_CRONTAB_STORE", None)
        for name in ("FAKE_CRONTAB_L_FAILURE", "FAKE_CRONTAB_CHANGE_ON_READ"):
            self.addCleanup(os.environ.pop, name, None)

    def run_main(self, *flags):
        out = io.StringIO()
        err = io.StringIO()
        status = cron_install.main(
            ["--table", self.table, "--repo", "/repo", "--home", "/home/u",
             "--crontab", self.crontab, "--backup-dir", self.backups,
             *flags], out, err)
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

    def test_an_unreadable_crontab_is_not_an_empty_one(self):
        self.seed("0 0 * * * keep-me\n")
        os.environ["FAKE_CRONTAB_L_FAILURE"] = "permission denied"
        status, _, err = self.run_main()
        self.assertEqual(status, 1)
        self.assertIn("permission denied", err)
        self.assertEqual(self.stored(), "0 0 * * * keep-me\n")

    def test_the_old_crontab_is_saved_before_it_is_replaced(self):
        self.seed("0 0 * * * keep-me\n")
        status, out, _ = self.run_main()
        self.assertEqual(status, 0)
        saved = os.listdir(self.backups)
        self.assertEqual(len(saved), 1)
        self.assertIn(os.path.join(self.backups, saved[0]), out)
        with open(os.path.join(self.backups, saved[0]),
                  encoding="utf-8") as f:
            self.assertEqual(f.read(), "0 0 * * * keep-me\n")

    def test_an_empty_crontab_needs_no_backup(self):
        self.run_main()
        self.assertFalse(os.path.exists(self.backups))

    def test_only_the_marker_the_tool_writes_is_ours(self):
        mentions = ("# dcfs-cron: lines are managed by cron_install\n"
                    "0 0 * * * echo hi  # dcfs-cron: not ours at all\n")
        self.seed(mentions)
        self.run_main()
        self.assertTrue(self.stored().startswith(mentions))

    def test_managed_lines_stay_in_place_when_others_are_appended(self):
        self.run_main()
        with open(self.store, "a", encoding="utf-8") as f:
            f.write("0 5 * * * /appended.sh\n")
        before = self.stored()
        status, _, _ = self.run_main("--check")
        self.assertEqual(status, 0)
        self.run_main()
        self.assertEqual(self.stored(), before)

    def test_a_crontab_changed_since_it_was_read_is_not_overwritten(self):
        self.seed("0 0 * * * keep-me\n")
        os.environ["FAKE_CRONTAB_CHANGE_ON_READ"] = "1"
        status, _, err = self.run_main()
        self.assertEqual(status, 1)
        self.assertIn("changed while", err)
        self.assertNotIn("dcfs-cron", self.stored())

    def test_another_session_with_the_same_script_is_not_a_clash(self):
        with open(self.table, "w", encoding="utf-8") as f:
            f.write("s\t0 * * * *\tpython3 -I tools/agents/s.py "
                    "~/.cache/dcfs/a.state hi\ts.log\n")
        self.seed("1 * * * * python3 tools/agents/s.py /x/b.state\n")
        self.assertEqual(self.run_main()[0], 0)
        self.seed("1 * * * * python3 tools/agents/s.py /x/a.state\n")
        self.assertEqual(self.run_main()[0], 1)

    def test_a_lane_or_a_runfiles_tree_is_not_a_default_repository(self):
        lane = "/home/u/dircachefs/lanes/lane-3"
        self.assertIsNone(cron_install.default_repo(
            lane + "/tools/agents/cron_install.py", {}))
        self.assertIsNone(cron_install.default_repo(
            "/anywhere/x.py", {"BUILD_WORKSPACE_DIRECTORY": lane}))
        self.assertIsNone(cron_install.default_repo(
            "/b/bin/tools/agents/cron_install.runfiles/_main/tools/agents/"
            "cron_install.py", {}))
        self.assertEqual(cron_install.default_repo(
            "/anywhere/runfiles/x.py", {"BUILD_WORKSPACE_DIRECTORY": "/m"}),
            "/m")
        self.assertEqual(cron_install.default_repo(
            "/m/tools/agents/cron_install.py", {}), "/m")

    def test_a_relative_repository_is_made_absolute(self):
        out = io.StringIO()
        cron_install.main(
            ["--table", self.table, "--repo", ".", "--home", "/h",
             "--crontab", self.crontab, "--backup-dir", self.backups,
             "--dry-run"], out, io.StringIO())
        self.assertIn(f"cd {os.getcwd()} &&", out.getvalue())

    def test_the_backup_is_private_to_the_user(self):
        self.seed("0 0 * * * keep-me\n")
        self.run_main()
        path = os.path.join(self.backups, os.listdir(self.backups)[0])
        self.assertEqual(stat.S_IMODE(os.stat(path).st_mode), 0o600)

    def test_the_backup_is_saved_before_the_crontab_is_read_again(self):
        self.seed("0 0 * * * keep-me\n")
        os.environ["FAKE_CRONTAB_CHANGE_ON_READ"] = "1"
        self.run_main()
        self.assertEqual(len(os.listdir(self.backups)), 1)

    def test_the_repository_and_paths_are_quoted(self):
        out = io.StringIO()
        cron_install.main(
            ["--table", self.table, "--repo", "/my repo", "--home", "/h",
             "--crontab", self.crontab, "--backup-dir", self.backups,
             "--dry-run"], out, io.StringIO())
        self.assertIn("cd '/my repo' &&", out.getvalue())

    def test_a_bad_table_is_refused_with_its_line_number(self):
        for text, fragment in (
                ("a\t* * * *\tcmd\tlog\n", "table:1: schedule"),
                ("a\t* * * * *\tcmd\n", "table:1: 4 fields"),
                ("a\t* * * * *\tx.py\tl\na\t* * * * *\tx.py\tl\n",
                 "table:2: duplicate name a"),
                ("a b\t* * * * *\tx.py\tl\n", "table:1: name"),
                ("a\t* * * * *\tx.py\t/abs/l\n", "table:1: log"),
                ("a\t* * * * *\tnot-a-script\tl\n", "table:1: command"),
                ("a\t* * * * *\tpython3 -I x.py 'oops\tl\n",
                 "table:1: command"),
                ("a\t* * * * *\tpython3 -I x.py a\\%b\tl\n",
                 "table:1: command")):
            with open(self.table, "w", encoding="utf-8") as f:
                f.write(text)
            status, _, err = self.run_main()
            self.assertEqual(status, 1, text)
            self.assertIn(fragment, err)

    def test_a_row_that_wakes_a_coordinator_is_refused(self):
        # A timer that wakes a coordinator spends a turn whether or not
        # anything happened (russ, 2026-11-14: "if it's a timer (banned!)
        # then it may be wasting tokens doing 'nothing'"; F957): every
        # script that queues or delivers a coordinator turn is refused.
        for command in (
                "python3 -I tools/agents/foreman_session.py s.json msg",
                "python3 -I tools/agents/tell.py Lamport msg",
                "python3 -I tools/agents/wake_orchestrator.py msg",
                "python3 -I tools/agents/x.py ~/.cache/dcfs/foreman-11"
                ".session.json",
                "python3 -I tools/agents/x.py wake-orchestrator.sh msg",
                "python3 -I 'tools/agents/tell.py' Lamport msg",
                "python3 -I tools/agents/x.py "
                "--state=\"~/.cache/dcfs/x.session.json\"",
                "python3 -I tools/agents/dashboard_lanes.py sweep-deferred"):
            with self.subTest(command=command):
                with open(self.table, "w", encoding="utf-8") as f:
                    f.write(f"a\t* * * * *\t{command}\tl\n")
                status, _, err = self.run_main()
                self.assertEqual(status, 1)
                self.assertIn("table:1: command", err)
                self.assertIn("wakes a coordinator", err)

    def test_another_dashboard_lanes_subcommand_is_not_refused(self):
        # Only sweep-deferred starts coordinator turns (it queues a
        # foreman_session.py unit per coordinator state; F957).
        with open(self.table, "w", encoding="utf-8") as f:
            f.write("a\t* * * * *\tpython3 -I tools/agents/dashboard_lanes.py "
                    "ledger\tl\n")
        self.assertEqual(self.run_main()[0], 0)

    def test_a_missing_table_is_an_error(self):
        os.remove(self.table)
        status, _, err = self.run_main()
        self.assertEqual(status, 1)
        self.assertIn("cannot read the table", err)

    def test_a_crontab_that_cannot_be_written_is_an_error(self):
        with open(self.crontab, "w", encoding="utf-8") as f:
            f.write(UNWRITABLE_CRONTAB)
        status, _, err = self.run_main()
        self.assertEqual(status, 1)
        self.assertIn("the crontab: ", err)
        self.assertIn("cannot write the spool", err)
        self.assertFalse(os.path.exists(self.store))

    def test_the_checked_in_table_is_valid(self):
        here = os.path.dirname(os.path.abspath(cron_install.__file__))
        with open(os.path.join(here, "cron.tsv"), encoding="utf-8") as f:
            rows = cron_install.parse_table(f.read())
        self.assertEqual(sorted(row.name for row in rows if row.name.startswith(
            "sweeps-")), ["sweeps-daily", "sweeps-weekly"])
        for row in rows:
            self.assertTrue(row.command.startswith("python3 -I tools/"))


if __name__ == "__main__":
    unittest.main()
