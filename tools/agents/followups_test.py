# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for followups.py: which follow-ups have fired, and the one wake."""

import ctypes
import datetime
import errno
import io
import json
import os
import random
import select
import subprocess
import tempfile
import unittest

import followups

# pidfd_open(2) is the same number on every architecture (since Linux 5.3), and
# os.pidfd_open is missing from Bazel's Python (as foreman_test.py notes).
SYS_PIDFD_OPEN = 434


def pidfd_open(pid):
    libc = ctypes.CDLL(None, use_errno=True)
    return libc.syscall(SYS_PIDFD_OPEN, pid, 0)


HEADER = "id\tdate\towner\ttrigger\twhat\tstatus\n"
TODAY = datetime.date(2026, 10, 24)


def row(id_, trigger, owner="orchestrator", status="open", what="do it"):
    return "\t".join([id_, "2026-10-23", owner, trigger, what, status]) + "\n"


def parsed(*rows):
    found, problems = followups.parse(HEADER + "".join(rows))
    assert not problems, problems
    return found


def fired_ids(*rows, subjects=(), today=TODAY):
    return [r["id"] for r in followups.fired(
        parsed(*rows), list(subjects), today)]


class ParseTest(unittest.TestCase):

    def problems(self, *rows, header=HEADER):
        return followups.parse(header + "".join(rows))[1]

    def test_a_good_file_has_a_dict_per_row(self):
        found, problems = followups.parse(
            HEADER + row("F1", "merged:25.71", what="triage"))
        self.assertEqual([], problems)
        self.assertEqual(
            [dict(id="F1", date="2026-10-23", owner="orchestrator",
                  trigger="merged:25.71", what="triage", status="open")],
            found)

    def test_free_text_is_a_trigger(self):
        for text in ("next foreman brief", "25.71 fact-check merged",
                     "Max week resets (Fri 10-30 01:00) or 25.118 merges",
                     "the 25.27-emb run reports (~/.cache/x/report.md)"):
            with self.subTest(text=text):
                self.assertEqual([], self.problems(row("F1", text)))

    def test_every_form_takes_a_parenthesised_note(self):
        for text in ("merged:25.27 (the benchmark note lands)",
                     "closed:F1 (another row)", "date:2026-11-07 (a cron)"):
            with self.subTest(text=text):
                self.assertEqual(
                    [], self.problems(row("F1", "merged:1.1"),
                                      row("F2", text)))

    def test_a_status_may_be_empty(self):
        self.assertEqual([], self.problems(row("F1", "now", status="")))

    def test_the_header_must_be_the_six_columns(self):
        problems = self.problems(header="id\tdate\towner\ttrigger\twhat\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("header", problems[0])

    def test_a_row_of_seven_fields_is_reported_with_its_line(self):
        problems = self.problems(
            row("F1", "now"), row("F2", "now").replace("\topen", "\t\topen"))
        self.assertEqual(1, len(problems), problems)
        self.assertIn("line 3", problems[0])
        self.assertIn("7 fields, want 6", problems[0])

    def test_a_row_of_five_fields_is_reported(self):
        problems = self.problems("F1\t2026-10-23\towner\tnow\tdone\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("5 fields, want 6", problems[0])

    def test_a_repeated_id_is_reported(self):
        problems = self.problems(row("F1", "now"), row("F1", "later"))
        self.assertEqual(1, len(problems), problems)
        self.assertIn("F1", problems[0])
        self.assertIn("line 3", problems[0])
        self.assertIn("line 2", problems[0])

    def test_an_id_is_F_and_a_number(self):
        self.assertEqual(1, len(self.problems(row("G1", "now"))))
        self.assertEqual(1, len(self.problems(row("F", "now"))))

    def test_a_date_is_a_real_day(self):
        problems = self.problems(
            row("F1", "now").replace("2026-10-23", "2026-13-45"))
        self.assertEqual(1, len(problems), problems)
        self.assertIn("date", problems[0])

    def test_an_owner_is_not_empty(self):
        self.assertEqual(1, len(self.problems(row("F1", "now", owner=""))))

    def test_a_blank_line_is_reported(self):
        problems = self.problems(row("F1", "now"), "\n", row("F2", "now"))
        self.assertEqual(1, len(problems), problems)
        self.assertIn("line 3", problems[0])

    def test_a_malformed_form_is_reported_not_taken_for_free_text(self):
        for text in ("merged:", "merged:25.71 and 25.72", "merged:soon",
                     "closed:", "closed:25.71", "date:", "date:tomorrow",
                     "date:2026-02-30", "date:2026-11-07 on the dot"):
            with self.subTest(text=text):
                problems = self.problems(row("F1", text))
                self.assertEqual(1, len(problems), problems)
                self.assertIn(text.split(":")[0] + ":", problems[0])

    def test_closed_must_name_a_row_of_the_file(self):
        self.assertEqual(
            [], self.problems(row("F1", "now"), row("F2", "closed:F1")))
        problems = self.problems(row("F2", "closed:F9"))
        self.assertEqual(1, len(problems), problems)
        self.assertIn("F9", problems[0])

    def test_a_form_in_the_middle_of_text_is_free_text(self):
        self.assertEqual([], self.problems(row("F1", "after merged:soon")))

    def test_every_problem_is_listed_not_only_the_first(self):
        problems = self.problems(row("F1", "merged:"), row("F1", "date:x"))
        self.assertEqual(3, len(problems), problems)


class EdgeTest(unittest.TestCase):

    def test_an_empty_file_has_no_header(self):
        rows, problems = followups.parse("")
        self.assertEqual([], rows)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("header", problems[0])

    def test_a_subject_with_no_step_is_no_step(self):
        self.assertEqual(
            [], fired_ids(row("F1", "merged:25.71"),
                          subjects=["", ": 25.71", " 25.71: x"]))


class FiredTest(unittest.TestCase):

    def test_merged_fires_on_a_subject_that_starts_with_the_step(self):
        self.assertEqual(
            ["F1"], fired_ids(row("F1", "merged:25.71"),
                              subjects=["25.71: fact-check the survey"]))

    def test_merged_does_not_fire_before_the_step_lands(self):
        self.assertEqual(
            [], fired_ids(row("F1", "merged:25.71"),
                          subjects=["25.70: x", "plan: 25.71 queued"]))

    def test_merged_names_a_whole_step_not_a_prefix_of_one(self):
        subjects = ["25.710: x", "25.71a: x", "25.7: x"]
        self.assertEqual(
            [], fired_ids(row("F1", "merged:25.71"), subjects=subjects))
        self.assertEqual(
            ["F2"], fired_ids(row("F2", "merged:25.71a"), subjects=subjects))

    def test_merged_takes_a_step_with_a_review_round_or_a_space(self):
        self.assertEqual(
            ["F1", "F2"],
            fired_ids(row("F1", "merged:26.46-r3"), row("F2", "merged:25.118"),
                      subjects=["26.46-r3: umount helper",
                                "25.118 review: fix"]))

    def test_merged_ignores_a_note_after_the_step(self):
        self.assertEqual(
            ["F1"], fired_ids(row("F1", "merged:25.27 (the note lands)"),
                              subjects=["25.27: benchmark"]))

    def test_closed_fires_when_the_other_row_is_done(self):
        rows = (row("F1", "now", status="done: 25.1 merged abc"),
                row("F2", "closed:F1"))
        self.assertEqual(["F2"], fired_ids(*rows))

    def test_closed_does_not_fire_while_the_other_row_is_open(self):
        for status in ("open", "open: in the queue", "", "standing"):
            with self.subTest(status=status):
                self.assertEqual(
                    [], fired_ids(row("F1", "now", status=status),
                                  row("F2", "closed:F1")))

    def test_date_fires_on_the_day_and_after_not_before(self):
        self.assertEqual([], fired_ids(row("F1", "date:2026-10-25")))
        self.assertEqual(["F1"], fired_ids(row("F1", "date:2026-10-24")))
        self.assertEqual(["F1"], fired_ids(row("F1", "date:2026-01-01")))

    def test_free_text_never_fires(self):
        self.assertEqual(
            [], fired_ids(row("F1", "next foreman brief"),
                          row("F2", "25.71 merged"),
                          subjects=["25.71: x"]))

    def test_a_row_that_is_not_open_is_not_listed(self):
        for status in ("done: merged abc", "done 2026-10-24: x", "standing"):
            with self.subTest(status=status):
                self.assertEqual(
                    [], fired_ids(row("F1", "merged:25.71", status=status),
                                  subjects=["25.71: x"]))

    def test_an_empty_status_counts_as_open(self):
        self.assertEqual(
            ["F1"], fired_ids(row("F1", "merged:25.71", status=""),
                              subjects=["25.71: x"]))

    def test_only_the_fired_rows_are_listed_in_file_order(self):
        subjects = ["25.71: x", "25.72: y"]
        self.assertEqual(
            ["F2", "F4"],
            fired_ids(row("F1", "merged:25.73"), row("F2", "merged:25.72"),
                      row("F3", "date:2027-01-01"), row("F4", "merged:25.71"),
                      row("F5", "free text"), subjects=subjects))

    def test_the_subjects_are_wanted_only_for_a_merged_row(self):
        self.assertFalse(followups.wants_subjects(parsed(row("F1", "now"))))
        self.assertTrue(followups.wants_subjects(
            parsed(row("F1", "merged:1.1"))))
        self.assertFalse(followups.wants_subjects(
            parsed(row("F1", "merged:1.1", status="done"))))


def git(repo, *args):
    subprocess.run(["git", "-C", repo, *args], check=True,
                   capture_output=True, text=True)


def write_rows(directory, followups_text):
    """One file per row of `followups_text` (the header, then rows), named
    by the row's id, as docs/plan/followups/ holds them (F853)."""
    os.makedirs(directory, exist_ok=True)
    for line in followups_text.split("\n")[1:]:
        if line:
            write_file(os.path.join(directory, line.split("\t")[0] + ".tsv"),
                       line + "\n")


def write_file(path, text):
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


class DirectoryTest(unittest.TestCase):
    """docs/plan/followups/ holds one file per row, named by its id."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = os.path.join(tmp.name, "followups")

    def problems(self):
        return followups.parse_files(followups.read_dir(self.dir))[1]

    def test_rows_come_back_in_the_order_of_their_numbers(self):
        write_rows(self.dir, HEADER + row("F10", "x") + row("F9", "y")
                   + row("F100", "z"))

        rows, problems = followups.parse_files(followups.read_dir(self.dir))

        self.assertEqual([], problems)
        self.assertEqual(["F9", "F10", "F100"], [r["id"] for r in rows])

    def test_a_missing_directory_is_none(self):
        self.assertIsNone(followups.read_dir(self.dir))

    def test_a_file_not_named_by_an_id_is_a_problem(self):
        write_rows(self.dir, HEADER + row("F1", "x"))
        write_file(os.path.join(self.dir, "notes.txt"), "hello\n")

        problems = self.problems()

        self.assertEqual(1, len(problems), problems)
        self.assertIn("notes.txt", problems[0])

    def test_a_subdirectory_is_a_problem_not_a_crash(self):
        write_rows(self.dir, HEADER + row("F1", "x"))
        os.makedirs(os.path.join(self.dir, "F2.tsv"))

        problems = self.problems()

        self.assertEqual(1, len(problems), problems)
        self.assertIn("F2.tsv", problems[0])

    def test_a_row_whose_id_is_not_its_file_name_is_a_problem(self):
        os.makedirs(self.dir)
        write_file(os.path.join(self.dir, "F2.tsv"), row("F3", "x"))

        problems = self.problems()

        self.assertEqual(1, len(problems), problems)
        self.assertIn("F2.tsv", problems[0])
        self.assertIn("F3", problems[0])

    def test_a_file_of_two_lines_is_a_problem(self):
        os.makedirs(self.dir)
        write_file(os.path.join(self.dir, "F1.tsv"),
                   row("F1", "x") + row("F1", "y"))

        problems = self.problems()

        self.assertEqual(1, len(problems), problems)
        self.assertIn("F1.tsv", problems[0])

    def test_a_file_whose_newline_is_not_at_its_end_is_a_problem(self):
        os.makedirs(self.dir)
        write_file(os.path.join(self.dir, "F1.tsv"), row("F1", "x") + "tail")

        problems = self.problems()

        self.assertEqual(1, len(problems), problems)
        self.assertIn("F1.tsv", problems[0])

    def test_a_file_that_is_no_utf8_is_a_problem_not_a_crash(self):
        os.makedirs(self.dir)
        with open(os.path.join(self.dir, "F1.tsv"), "wb") as f:
            f.write(b"F1\t\xff\n")

        problems = self.problems()

        self.assertEqual(1, len(problems), problems)
        self.assertIn("F1.tsv", problems[0])

    def test_a_row_defect_names_the_file(self):
        write_rows(self.dir, HEADER + row("F1", "x") + row("F2", "merged:"))

        problems = self.problems()

        self.assertEqual(1, len(problems), problems)
        self.assertTrue(problems[0].startswith("F2.tsv: "), problems)

    def test_a_closed_trigger_may_name_any_file(self):
        write_rows(self.dir, HEADER + row("F1", "closed:F2") + row("F2", "x"))

        self.assertEqual([], self.problems())


class UnissuedIdsTest(unittest.TestCase):
    """unissued_ids: the added ids, the unissued ones and the register problem.

    The ids a branch adds, which of them neither the register nor the seeds
    issued, and why the register could not be read.
    """

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.register = os.path.join(tmp.name, "issued")

    def test_no_added_rows_needs_no_register(self):
        self.assertEqual(([], [], None), followups.unissued_ids(
            ["F1"], ["F1"], self.register, lambda: self.fail("read"), ()))

    def test_missing_register_has_a_typed_problem_without_an_error(self):
        added, unissued, problem = followups.unissued_ids(
            [], ["F1"], self.register, lambda: self.fail("read"), ())

        self.assertEqual((["F1"], []), (added, unissued))
        self.assertEqual(followups.RegisterStatus.MISSING, problem.status)
        self.assertIsNone(problem.error)

    def test_unreadable_register_keeps_the_original_error(self):
        write_file(self.register, "")
        for error in (OSError("unreadable"), ValueError("malformed")):
            with self.subTest(error=error):
                def read_numbers():
                    raise error

                added, unissued, problem = followups.unissued_ids(
                    [], ["F1"], self.register, read_numbers, ())

                self.assertEqual((["F1"], []), (added, unissued))
                self.assertEqual(followups.RegisterStatus.UNREADABLE,
                                 problem.status)
                self.assertIs(error, problem.error)

    def test_readable_register_compares_exact_ids_and_includes_seeds(self):
        write_file(self.register, "")
        self.assertEqual(
            (["F2", "F3", "F02", "F4"], ["F02", "F4"], None),
            followups.unissued_ids(
                ["F1"], ["F1", "F2", "F3", "F02", "F4"], self.register,
                lambda: {2}, {3}))


class IdsAtTest(unittest.TestCase):
    """The row ids a revision holds, listed with git and no checkout, and
    whether it holds the single file of before the split."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.repo = make_repo(tmp.name, ["0: empty"], HEADER)
        os.rmdir(self.rows_dir())
        self.cwd = self.repo

    def commit(self, subject):
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "--allow-empty", "-m", subject)

    def ids_at(self, rev):
        def run_git(*args):
            return subprocess.run(["git", *args], cwd=self.cwd,
                                  capture_output=True, text=True,
                                  check=True).stdout
        return followups.ids_at(run_git, rev)

    def rows_dir(self):
        return os.path.join(self.repo, *followups.FOLLOWUPS_DIR)

    def test_the_files_of_the_directory(self):
        write_rows(self.rows_dir(), HEADER + row("F2", "x") + row("F10", "y"))
        self.commit("1: rows")

        self.assertEqual((["F2", "F10"], False), self.ids_at("HEAD"))

    def test_the_rows_of_the_single_file_of_before_the_split(self):
        write_file(os.path.join(self.repo, followups.OLD_FILE),
                   HEADER + row("F3", "x") + row("F1", "y"))
        self.commit("1: the old file")

        self.assertEqual((["F1", "F3"], True), self.ids_at("HEAD"))

    def test_a_revision_with_both_has_the_rows_of_both(self):
        # A move half done: a row in both places counts twice.
        write_rows(self.rows_dir(), HEADER + row("F2", "x"))
        write_file(os.path.join(self.repo, followups.OLD_FILE),
                   HEADER + row("F1", "y") + row("F2", "x"))
        self.commit("1: both")

        self.assertEqual((["F1", "F2", "F2"], True), self.ids_at("HEAD"))

    def test_a_revision_with_neither_has_no_rows(self):
        self.commit("1: nothing")

        self.assertEqual(([], False), self.ids_at("HEAD"))

    def test_a_file_that_is_no_row_counts_by_its_path(self):
        write_rows(self.rows_dir(), HEADER + row("F1", "x"))
        write_file(os.path.join(self.rows_dir(), "notes.txt"), "x\n")
        os.makedirs(os.path.join(self.rows_dir(), "old"))
        write_file(os.path.join(self.rows_dir(), "old", "F9.tsv"),
                   row("F9", "x"))
        self.commit("1: strays")

        self.assertEqual(
            (["F1", "docs/plan/followups/notes.txt",
              "docs/plan/followups/old/F9.tsv"], False), self.ids_at("HEAD"))

    def test_the_listing_does_not_depend_on_the_working_directory(self):
        write_rows(self.rows_dir(), HEADER + row("F1", "x"))
        self.commit("1: rows")
        self.cwd = os.path.join(self.repo, "docs")

        self.assertEqual((["F1"], False), self.ids_at("HEAD"))

    def test_a_revision_git_does_not_know_raises(self):
        with self.assertRaises(subprocess.CalledProcessError):
            self.ids_at("no-such-branch")


def make_repo(root, subjects, followups_text):
    """A repository whose main has one empty commit per subject."""
    repo = os.path.join(root, "repo")
    os.makedirs(os.path.join(repo, "docs", "plan"))
    git(repo, "init", "-q", "-b", "main")
    git(repo, "config", "user.email", "t@example.com")
    git(repo, "config", "user.name", "T")
    git(repo, "config", "commit.gpgsign", "false")
    for subject in subjects:
        git(repo, "commit", "-q", "--allow-empty", "-m", subject)
    write_rows(os.path.join(repo, *followups.FOLLOWUPS_DIR), followups_text)
    return repo


class MigrateTest(unittest.TestCase):
    """`followups.py migrate`, run where a rebase stopped on the single
    docs/plan/followups.tsv that main split into one file per row (F853),
    writes the commit's added and changed rows as files and resolves the
    file as deleted, unless main changed a row the commit changes too."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.repo = make_repo(tmp.name, ["0: empty"], HEADER)
        os.rmdir(os.path.join(self.repo, *followups.FOLLOWUPS_DIR))
        self.old = os.path.join(self.repo, followups.OLD_FILE)
        write_file(self.old, HEADER + row("F1", "x") + row("F2", "y")
                   + row("F3", "z"))
        self.commit("1: the single file")
        git(self.repo, "checkout", "-q", "-b", "work")
        # The branch edits F2, adds F4 and drops F3 in one commit.
        write_file(self.old, HEADER + row("F1", "x")
                   + row("F2", "y", status="done: landed") + row("F4", "w"))
        self.commit("2: rows")

    def stop(self, main_rows, backend="--merge"):
        """main splits the single file into `main_rows` (a header, then
        rows), and the branch's rebase onto it stops on the file."""
        git(self.repo, "checkout", "-q", "main")
        git(self.repo, "rm", "-q", followups.OLD_FILE)
        write_rows(os.path.join(self.repo, *followups.FOLLOWUPS_DIR),
                   main_rows)
        self.commit("3: the split")
        git(self.repo, "checkout", "-q", "work")
        stopped = subprocess.run(
            ["git", "-C", self.repo, "rebase", backend, "main"],
            capture_output=True, check=False)
        self.assertNotEqual(0, stopped.returncode)

    def commit(self, subject):
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", subject)

    def migrate(self, *flags, where=None):
        out, err = io.StringIO(), io.StringIO()
        code = followups.main(
            ["migrate", "--repo", where or self.repo, *flags], out, err)
        return code, out.getvalue(), err.getvalue()

    def resume(self):
        """`git rebase --continue`; whether the rebase stopped again."""
        return subprocess.run(
            ["git", "-C", self.repo, "-c", "core.editor=true", "rebase",
             "--continue"], capture_output=True, check=False).returncode != 0

    def read_row(self, row_id):
        with open(os.path.join(self.repo, followups.row_file(row_id)),
                  encoding="utf-8") as f:
            return f.read()

    def test_a_stopped_rebase_continues_with_the_rows_as_files(self):
        self.stop(HEADER + row("F1", "x") + row("F2", "y") + row("F3", "z")
                  + row("F5", "v"))

        code, out, err = self.migrate()

        self.assertEqual(0, code, err)
        self.assertIn("F2", out)
        self.assertIn("F4", out)
        self.assertIn("F3", err)
        git(self.repo, "-c", "core.editor=true", "rebase", "--continue")
        self.assertFalse(os.path.exists(self.old))
        self.assertEqual(row("F2", "y", status="done: landed"),
                         self.read_row("F2"))
        self.assertEqual(row("F4", "w"), self.read_row("F4"))
        # A row the commit dropped is kept: land refuses a lost row.
        self.assertEqual(row("F3", "z"), self.read_row("F3"))
        self.assertEqual(row("F5", "v"), self.read_row("F5"))

    def test_a_row_main_changed_too_is_left_to_merge_by_hand(self):
        # Main closed F2 while the branch edited it: writing the branch's
        # line would silently undo main's close.
        main_f2 = row("F2", "y", status="done: main closed it")
        self.stop(HEADER + row("F1", "x") + main_f2 + row("F3", "z"))

        code, _, err = self.migrate()

        self.assertEqual(1, code)
        self.assertIn("F2", err)
        self.assertEqual(main_f2, self.read_row("F2"))
        self.assertTrue(os.path.exists(self.old))

    def test_a_new_row_whose_id_main_has_is_refused(self):
        # Main took F4 for a row of its own: the branch's F4 is another row.
        main_f4 = row("F4", "main's own")
        self.stop(HEADER + row("F1", "x") + row("F2", "y") + row("F3", "z")
                  + main_f4)

        code, _, err = self.migrate()

        self.assertEqual(1, code)
        self.assertIn("F4", err)
        self.assertIn("f-number allocate", err)
        self.assertEqual(main_f4, self.read_row("F4"))

    def test_the_printed_advice_finishes_the_rebase_with_every_row(self):
        # Main closed F2 and took F4 for a row of its own; the commit edits
        # F2 and adds its own F4. Following migrate's advice (stage F2
        # merged by hand and say so, give the branch's F4 a new number)
        # finishes the rebase with no row of either side lost.
        main_f2 = row("F2", "y", status="done: main closed it")
        main_f4 = row("F4", "main's own")
        self.stop(HEADER + row("F1", "x") + main_f2 + row("F3", "z")
                  + main_f4)

        code, _, err = self.migrate()

        self.assertEqual(1, code)
        self.assertIn(main_f2.rstrip("\n"), err)
        self.assertIn(row("F2", "y", status="done: landed").rstrip("\n"),
                      err)
        self.assertIn("--resolved F2", err)
        self.assertIn("--renumber F4=", err)
        merged = row("F2", "y", status="done: main closed it; landed")
        write_file(os.path.join(self.repo, followups.row_file("F2")), merged)
        git(self.repo, "add", followups.row_file("F2"))

        code, _, err = self.migrate("--resolved", "F2", "--renumber",
                                    "F4=F9")

        self.assertEqual(0, code, err)
        self.assertFalse(self.resume())
        self.assertFalse(os.path.exists(self.old))
        self.assertEqual(merged, self.read_row("F2"))
        self.assertEqual(main_f4, self.read_row("F4"))
        self.assertEqual(row("F9", "w"), self.read_row("F9"))
        self.assertEqual(row("F3", "z"), self.read_row("F3"))

    def test_a_row_resolved_as_main_has_it_is_taken(self):
        # Main's line already holds the branch's change: the resolution is
        # main's file as it is, which leaves the index equal to HEAD.
        main_f2 = row("F2", "y", status="done: landed (merged abc)")
        self.stop(HEADER + row("F1", "x") + main_f2 + row("F3", "z"))
        self.assertEqual(1, self.migrate()[0])

        code, _, err = self.migrate("--resolved", "F2")

        self.assertEqual(0, code, err)
        self.assertFalse(self.resume())
        self.assertEqual(main_f2, self.read_row("F2"))
        self.assertEqual(row("F4", "w"), self.read_row("F4"))

    def test_a_renumbered_row_takes_a_later_commits_change(self):
        # The branch adds F6 in one commit and closes it in the next; main
        # took F6 for a row of its own. After --renumber F6=F9 at the first
        # stop, the second stop's change goes to F9, never to main's F6.
        git(self.repo, "checkout", "-q", "work")
        git(self.repo, "reset", "-q", "--hard", "main")
        write_file(self.old, HEADER + row("F1", "x") + row("F2", "y")
                   + row("F3", "z") + row("F6", "branch's"))
        self.commit("2: add F6")
        write_file(self.old, HEADER + row("F1", "x") + row("F2", "y")
                   + row("F3", "z")
                   + row("F6", "branch's", status="done: closed"))
        self.commit("3: close F6")
        main_f6 = row("F6", "main's own")
        self.stop(HEADER + row("F1", "x") + row("F2", "y") + row("F3", "z")
                  + main_f6)
        self.assertEqual(1, self.migrate()[0])

        code, _, err = self.migrate("--renumber", "F6=F9")

        self.assertEqual(0, code, err)
        self.assertTrue(self.resume())
        code, _, err = self.migrate()
        self.assertEqual(0, code, err)
        self.assertFalse(self.resume())
        self.assertEqual(main_f6, self.read_row("F6"))
        self.assertEqual(row("F9", "branch's", status="done: closed"),
                         self.read_row("F9"))

    def branch_adds(self, *rows):
        """The branch is one commit on main's first that adds `rows`."""
        git(self.repo, "reset", "-q", "--hard", "main")
        write_file(self.old, HEADER + row("F1", "x") + row("F2", "y")
                   + row("F3", "z") + "".join(rows))
        self.commit("2: add rows")

    def test_resolved_on_a_row_that_does_not_clash_is_refused(self):
        # Naming F4, which only needs writing, would skip it and lose it.
        self.stop(HEADER + row("F1", "x")
                  + row("F2", "y", status="done: main closed it")
                  + row("F3", "z"))

        code, _, err = self.migrate("--resolved", "F2", "--resolved", "F4")

        self.assertEqual(1, code)
        self.assertIn("F4", err)
        self.assertTrue(os.path.exists(self.old))
        self.assertFalse(os.path.exists(os.path.join(
            self.repo, followups.row_file("F4"))))

    def test_two_renumbers_onto_one_number_are_refused(self):
        self.branch_adds(row("F6", "six"), row("F7", "seven"))
        self.stop(HEADER + row("F1", "x") + row("F2", "y") + row("F3", "z")
                  + row("F6", "main's six") + row("F7", "main's seven"))

        code, _, err = self.migrate("--renumber", "F6=F9", "--renumber",
                                    "F7=F9")

        self.assertEqual(1, code)
        self.assertIn("F9", err)
        self.assertFalse(os.path.exists(os.path.join(
            self.repo, followups.row_file("F9"))))

    def test_a_renumber_onto_a_row_of_the_commit_is_refused(self):
        self.branch_adds(row("F6", "six"), row("F7", "seven"))
        self.stop(HEADER + row("F1", "x") + row("F2", "y") + row("F3", "z")
                  + row("F6", "main's six"))

        code, _, err = self.migrate("--renumber", "F6=F7")

        self.assertEqual(1, code)
        self.assertIn("F7", err)

    def test_a_renumber_where_no_merge_rebase_keeps_it_is_refused(self):
        # `git rebase --apply` keeps no rebase-merge/ directory, so a later
        # stop would not know the renumber.
        self.stop(HEADER + row("F1", "x") + row("F2", "y") + row("F3", "z")
                  + row("F4", "main's own"), backend="--apply")

        code, _, err = self.migrate("--renumber", "F4=F9")

        self.assertEqual(1, code)
        self.assertIn("rebase-merge", err)
        self.assertFalse(os.path.exists(os.path.join(
            self.repo, followups.row_file("F9"))))

    def test_a_later_commits_row_under_the_new_number_is_refused(self):
        # F6 became F9 at the first stop; the second commit adds its own
        # F9 and closes F6. Mapping F6 onto F9 there would put two rows
        # under F9: migrate refuses until F9 too is renumbered, and then
        # both rows survive.
        git(self.repo, "reset", "-q", "--hard", "main")
        rows = HEADER + row("F1", "x") + row("F2", "y") + row("F3", "z")
        write_file(self.old, rows + row("F6", "six"))
        self.commit("2: add F6")
        write_file(self.old, rows + row("F6", "six", status="done: closed")
                   + row("F9", "nine"))
        self.commit("3: close F6, add F9")
        main_f6 = row("F6", "main's six")
        self.stop(rows + main_f6)
        self.assertEqual(1, self.migrate()[0])
        self.assertEqual(0, self.migrate("--renumber", "F6=F9")[0])
        self.assertTrue(self.resume())

        code, _, err = self.migrate()

        self.assertEqual(1, code)
        self.assertIn("F9", err)
        code, _, err = self.migrate("--renumber", "F9=F10")
        self.assertEqual(0, code, err)
        self.assertFalse(self.resume())
        self.assertEqual(main_f6, self.read_row("F6"))
        self.assertEqual(row("F9", "six", status="done: closed"),
                         self.read_row("F9"))
        self.assertEqual(row("F10", "nine"), self.read_row("F10"))

    def test_restating_a_kept_renumber_is_accepted(self):
        self.stop(HEADER + row("F1", "x")
                  + row("F2", "y", status="done: main closed it")
                  + row("F3", "z") + row("F4", "main's own"))
        self.assertEqual(1, self.migrate("--renumber", "F4=F9")[0])

        code, _, err = self.migrate("--renumber", "F4=F9", "--resolved",
                                    "F2")

        self.assertEqual(0, code, err)
        self.assertFalse(self.resume())
        self.assertEqual(row("F9", "w"), self.read_row("F9"))

    def test_a_renumber_onto_a_row_main_has_is_refused(self):
        self.stop(HEADER + row("F1", "x") + row("F2", "y") + row("F3", "z")
                  + row("F4", "main's own"))

        code, _, err = self.migrate("--renumber", "F4=F3")

        self.assertEqual(1, code)
        self.assertIn("F3", err)
        self.assertEqual(row("F3", "z"), self.read_row("F3"))

    def test_a_clash_still_writes_the_rows_that_do_not_clash(self):
        self.stop(HEADER + row("F1", "x")
                  + row("F2", "y", status="done: main closed it")
                  + row("F3", "z"))

        code, _, _ = self.migrate()

        self.assertEqual(1, code)
        self.assertEqual(row("F4", "w"), self.read_row("F4"))
        self.assertTrue(os.path.exists(self.old))

    def test_a_row_main_already_holds_as_the_commit_has_it_is_fine(self):
        self.stop(HEADER + row("F1", "x")
                  + row("F2", "y", status="done: landed") + row("F3", "z"))

        code, _, err = self.migrate()

        self.assertEqual(0, code, err)
        git(self.repo, "-c", "core.editor=true", "rebase", "--continue")
        self.assertEqual(row("F4", "w"), self.read_row("F4"))

    def test_it_runs_from_a_subdirectory_of_the_lane(self):
        self.stop(HEADER + row("F1", "x") + row("F2", "y") + row("F3", "z"))

        code, _, err = self.migrate(where=os.path.join(self.repo, "docs"))

        self.assertEqual(0, code, err)
        self.assertEqual(row("F4", "w"), self.read_row("F4"))

    def test_nothing_stopped_on_the_single_file_is_an_error(self):
        code, _, err = self.migrate()

        self.assertEqual(1, code)
        self.assertIn(followups.OLD_FILE, err)


def single_file(rows):
    """The header, then `rows` (id -> line) in number order."""
    return HEADER + "".join(
        rows[i] + "\n" for i in sorted(rows, key=followups.number_order))


class RandomMigrateTest(unittest.TestCase):
    """The no-loss invariant of `followups.py migrate` over random scenarios
    (F856): one branch commit changes the single file, main splits it with
    changes of its own, and the rebase stops on the file. Whatever the
    scenario, no row of either side is lost or silently overwritten: with
    no clash every row the commit changed is its file as the commit wrote
    it and every other row main's; with a clash migrate refuses, names the
    row, and leaves every row of main as main has it. The seed of a failing
    scenario is in the failure message: SEEDS replays it."""

    SEEDS = range(20260101, 20260101 + 12)

    def scenario(self, rng):
        """(base, theirs, main): id -> line, the single file the branch
        started from, the branch's commit, main's split."""
        ids = ["F%d" % n for n in range(1, rng.randint(3, 7) + 1)]
        base = {i: row(i, "t" + i).rstrip("\n") for i in ids}
        fresh = ["F%d" % n for n in range(len(ids) + 1, len(ids) + 6)]
        theirs, main = {}, {}
        for i in ids:
            choice = rng.random()
            if choice < 0.2:
                continue  # the commit drops the row
            theirs[i] = (row(i, "t" + i, status="done: branch")
                         if choice < 0.5 else base[i]).rstrip("\n")
        for i in ids:
            main[i] = (row(i, "t" + i, status="done: main")
                       if rng.random() < 0.3 else base[i]).rstrip("\n")
        for i in rng.sample(fresh, rng.randint(0, 3)):
            theirs[i] = row(i, "branch's " + i).rstrip("\n")
        for i in rng.sample(fresh, rng.randint(0, 3)):
            main[i] = row(i, "main's " + i).rstrip("\n")
        for i in theirs:  # both sides make the same edit
            if theirs[i] != base.get(i) and rng.random() < 0.2:
                main[i] = theirs[i]
        if theirs == base:  # an empty commit would not stop the rebase
            theirs["F99"] = row("F99", "branch's own").rstrip("\n")
        return base, theirs, main

    def run_scenario(self, seed):
        base, theirs, main = self.scenario(random.Random(seed))
        with tempfile.TemporaryDirectory() as tmp:
            repo = make_repo(tmp, ["0: empty"], HEADER)
            os.rmdir(os.path.join(repo, *followups.FOLLOWUPS_DIR))
            old = os.path.join(repo, followups.OLD_FILE)
            write_file(old, single_file(base))
            git(repo, "add", "-A")
            git(repo, "commit", "-q", "-m", "1: the single file")
            git(repo, "checkout", "-q", "-b", "work")
            write_file(old, single_file(theirs))
            git(repo, "add", "-A")
            git(repo, "commit", "-q", "-m", "2: rows")
            git(repo, "checkout", "-q", "main")
            git(repo, "rm", "-q", followups.OLD_FILE)
            write_rows(os.path.join(repo, *followups.FOLLOWUPS_DIR),
                       single_file(main))
            git(repo, "add", "-A")
            git(repo, "commit", "-q", "-m", "3: the split")
            git(repo, "checkout", "-q", "work")
            stopped = subprocess.run(
                ["git", "-C", repo, "rebase", "--merge", "main"],
                capture_output=True, check=False)
            self.assertNotEqual(0, stopped.returncode, "seed %d" % seed)
            out, err = io.StringIO(), io.StringIO()
            code = followups.main(["migrate", "--repo", repo], out, err)
            held = {}
            directory = os.path.join(repo, *followups.FOLLOWUPS_DIR)
            for name in os.listdir(directory):
                with open(os.path.join(directory, name),
                          encoding="utf-8") as f:
                    held[name[:-len(".tsv")]] = f.read().rstrip("\n")
            clashes = sorted(
                (i for i in theirs
                 if theirs[i] != base.get(i) and i in main
                 and main[i] not in (base.get(i), theirs[i])),
                key=followups.number_order)
            why = "seed %d: base %s theirs %s main %s: %s" % (
                seed, base, theirs, main, err.getvalue())
            if clashes:
                self.assertEqual(1, code, why)
                for i in clashes:
                    self.assertIn("- %s " % i, err.getvalue(), why)
                self.assertTrue(os.path.exists(old), why)
            else:
                self.assertEqual(0, code, why)
            # A clashing row stays main's; every other row is as the
            # commit wrote it if the commit changed it, else main's.
            for i in set(main) | set(theirs):
                if i in clashes:
                    expected = main[i]
                elif i in theirs and theirs[i] != base.get(i):
                    expected = theirs[i]
                else:
                    expected = main[i]
                self.assertEqual(expected, held.get(i), "%s: %s" % (i, why))

    def test_no_row_of_either_side_is_lost_or_overwritten(self):
        for seed in self.SEEDS:
            with self.subTest(seed=seed):
                self.run_scenario(seed)


class MainTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = tmp.name

    def run_fired(self, repo, today=TODAY):
        out, err = io.StringIO(), io.StringIO()
        code = followups.main(["fired", "--repo", repo], out, err, today)
        return code, out.getvalue(), err.getvalue()

    def test_a_fired_merged_row_is_listed_and_only_it(self):
        repo = make_repo(
            self.root, ["25.70: x", "25.71: fact-check", "plan: y"],
            HEADER + row("F1", "merged:25.71", what="triage the survey")
            + row("F2", "merged:25.72") + row("F3", "next foreman brief")
            + row("F4", "date:2027-01-01")
            + row("F5", "merged:25.71", status="done: abc"))
        code, out, err = self.run_fired(repo)
        self.assertEqual((0, ""), (code, err))
        self.assertEqual(
            "F1\torchestrator\tmerged:25.71\ttriage the survey\n", out)

    def test_nothing_fired_prints_nothing(self):
        repo = make_repo(self.root, ["25.70: x"],
                         HEADER + row("F1", "merged:25.71"))
        self.assertEqual((0, "", ""), self.run_fired(repo))

    def test_a_squash_or_merge_commit_subject_counts_too(self):
        repo = make_repo(self.root, ["26.46-r3: umount helper"],
                         HEADER + row("F1", "merged:26.46-r3"))
        self.assertIn("F1", self.run_fired(repo)[1])

    def test_fired_asks_for_each_subject_with_its_commit_time(self):
        # One main's-log call serves fired and the dashboard: the commit
        # times the dashboard needs to date a merged: trigger's firing ride
        # beside the subjects fired reads, and fired_command parses the
        # subjects back out.
        repo = make_repo(self.root, ["25.71: fact-check"],
                         HEADER + row("F1", "merged:25.71"))
        calls = []

        def run(argv):
            calls.append(list(argv))
            # Any epoch second stands in: fired reads the subject, not the
            # time.
            return 0, "0 25.71: fact-check\n"

        out, err = io.StringIO(), io.StringIO()
        self.assertEqual(0, followups.main(
            ["fired", "--repo", repo], out, err, TODAY, run))
        self.assertEqual(
            ["git", "-C", repo, "log", "main", "--format=%ct %s"], calls[0])
        self.assertEqual(
            "F1\torchestrator\tmerged:25.71\tdo it\n", out.getvalue())

    def test_a_malformed_file_is_an_error_naming_the_problems(self):
        repo = make_repo(self.root, [], HEADER + row("F1", "merged:"))
        code, out, err = self.run_fired(repo)
        self.assertEqual((1, ""), (code, out))
        self.assertIn("merged:", err)
        self.assertIn("F1.tsv", err)

    def test_a_missing_directory_is_an_error(self):
        repo = make_repo(self.root, [], HEADER)
        os.rmdir(os.path.join(repo, *followups.FOLLOWUPS_DIR))
        code, out, err = self.run_fired(repo)
        self.assertEqual((1, ""), (code, out))
        self.assertIn("docs/plan/followups", err)

    def test_git_failing_is_an_error_when_a_merged_row_needs_it(self):
        repo = make_repo(self.root, [], HEADER + row("F1", "merged:25.71"))
        code, out, err = self.run_fired(repo)
        self.assertEqual((1, ""), (code, out))
        self.assertIn("git", err)

    def test_git_is_not_run_when_no_row_needs_it(self):
        repo = make_repo(self.root, [], HEADER + row("F1", "date:2020-01-01"))
        code, out, _ = self.run_fired(repo)
        self.assertEqual(0, code)
        self.assertIn("F1", out)

    def test_git_that_cannot_run_is_an_error(self):
        repo = make_repo(self.root, [], HEADER + row("F1", "merged:25.71"))

        def no_git(argv):
            raise FileNotFoundError(2, "No such file", argv[0])
        out, err = io.StringIO(), io.StringIO()
        self.assertEqual(1, followups.main(
            ["fired", "--repo", repo], out, err, TODAY, no_git))
        self.assertEqual("", out.getvalue())
        self.assertIn("git", err.getvalue())

    def test_a_usage_error_is_exit_2(self):
        out, err = io.StringIO(), io.StringIO()
        self.assertEqual(2, followups.main(["nonsense"], out, err, TODAY))


class FakeWake:
    """A fake wake command: records the calls, answers as told."""

    def __init__(self, returncode=0):
        self.calls = []
        self.returncode = returncode

    def __call__(self, argv):
        self.calls.append(list(argv))
        return self.returncode, "out"


class WakeTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.state = os.path.join(tmp.name, "cache", "attempted.json")
        self.script = "/h/.config/dcfs/wake-orchestrator.sh"
        self.wake = FakeWake()

    def fired(self, *rows):
        return [dict(r, trigger="merged:1.1") for r in parsed(*rows)]

    def wake_new(self, *rows):
        return followups.wake_new(
            self.fired(*rows), self.state, self.script, self.wake)

    def test_a_fired_orchestrator_row_wakes_once_naming_it(self):
        self.assertIsNone(self.wake_new(row("F31", "x", what="merge it")))
        self.assertEqual(1, len(self.wake.calls))
        argv = self.wake.calls[0]
        self.assertEqual(self.script, argv[0])
        self.assertEqual(2, len(argv))
        self.assertIn("F31", argv[1])
        self.assertIn("merge it", argv[1])
        self.assertNotIn("\n", argv[1])

    def test_a_long_what_is_cut_to_the_width_with_its_ellipsis(self):
        self.wake_new(row("F31", "x", what="x" * 200))
        message = self.wake.calls[0][1]
        self.assertIn("x" * (followups.WHAT_CHARS - 3) + "...", message)
        self.assertNotIn("x" * (followups.WHAT_CHARS - 2), message)

    def test_a_second_run_does_not_wake_again(self):
        self.wake_new(row("F31", "x"))
        self.assertIsNone(self.wake_new(row("F31", "x")))
        self.assertEqual(1, len(self.wake.calls))

    def test_a_new_row_wakes_naming_only_the_new_one(self):
        self.wake_new(row("F31", "x"))
        self.wake_new(row("F31", "x"), row("F46", "x"))
        self.assertEqual(2, len(self.wake.calls))
        self.assertIn("F46", self.wake.calls[1][1])
        self.assertNotIn("F31", self.wake.calls[1][1])

    def test_several_new_rows_are_one_wake(self):
        self.wake_new(row("F31", "x"), row("F46", "x"))
        self.assertEqual(1, len(self.wake.calls))
        self.assertIn("F31", self.wake.calls[0][1])
        self.assertIn("F46", self.wake.calls[0][1])

    def test_nothing_fired_wakes_no_one(self):
        self.assertIsNone(self.wake_new())
        self.assertEqual([], self.wake.calls)
        self.assertFalse(os.path.exists(self.state))

    def test_a_row_owned_by_someone_else_does_not_wake(self):
        self.wake_new(row("F2", "x", owner="foreman-2"))
        self.assertEqual([], self.wake.calls)

    def test_the_state_file_lists_the_rows_attempted(self):
        self.wake_new(row("F31", "x"), row("F46", "x"))
        with open(self.state, encoding="utf-8") as f:
            self.assertEqual(["F31", "F46"], json.load(f)["attempted"])

    def test_the_rows_are_recorded_before_the_script_runs(self):
        seen = []

        def run(argv):
            with open(self.state, encoding="utf-8") as f:
                seen.append(json.load(f)["attempted"])
            return 0, ""
        followups.wake_new(
            self.fired(row("F31", "x")), self.state, self.script, run)
        self.assertEqual([["F31"]], seen)

    def test_a_failed_wake_is_reported_once_and_never_repeated(self):
        self.wake.returncode = 1
        error = self.wake_new(row("F31", "x"))
        self.assertIn("F31", error)
        self.assertIn("exited 1", error)
        self.assertIsNone(self.wake_new(row("F31", "x")))
        self.assertEqual(1, len(self.wake.calls))

    def test_a_script_that_cannot_run_is_reported_once(self):
        calls = []

        def broken(argv):
            calls.append(argv)
            raise FileNotFoundError(2, "No such file", argv[0])
        fired = self.fired(row("F31", "x"))
        error = followups.wake_new(fired, self.state, self.script, broken)
        self.assertIn(self.script, error)
        self.assertIsNone(
            followups.wake_new(fired, self.state, self.script, broken))
        self.assertEqual(1, len(calls))

    def test_a_script_that_times_out_is_reported_once(self):
        calls = []

        def stuck(argv):
            calls.append(argv)
            raise subprocess.TimeoutExpired(argv, 300)
        fired = self.fired(row("F31", "x"))
        error = followups.wake_new(fired, self.state, self.script, stuck)
        self.assertIn("F31", error)
        self.assertIn("300", error)
        self.assertIsNone(
            followups.wake_new(fired, self.state, self.script, stuck))
        self.assertEqual(1, len(calls))

    def test_an_unreadable_state_wakes_no_one_and_says_so(self):
        os.makedirs(os.path.dirname(self.state))
        with open(self.state, "w", encoding="utf-8") as f:
            f.write("{not json")
        error = self.wake_new(row("F31", "x"))
        self.assertIn(self.state, error)
        self.assertEqual([], self.wake.calls)

    def test_a_state_of_another_shape_wakes_no_one_and_says_so(self):
        os.makedirs(os.path.dirname(self.state))
        with open(self.state, "w", encoding="utf-8") as f:
            f.write('{"attempted": "F31"}')
        self.assertIn(self.state, self.wake_new(row("F31", "x")))
        self.assertEqual([], self.wake.calls)

    def test_a_state_that_cannot_be_written_wakes_no_one_and_says_so(self):
        # Its directory is a file, so the directory cannot be made.
        parent = os.path.dirname(self.state)
        with open(parent, "w", encoding="utf-8") as f:
            f.write("a file")
        error = self.wake_new(row("F31", "x"))
        self.assertIn(self.state, error)
        self.assertEqual([], self.wake.calls)

    def test_no_script_wakes_no_one(self):
        self.assertIsNone(followups.wake_new(
            self.fired(row("F31", "x")), self.state, "", self.wake))
        self.assertEqual([], self.wake.calls)


class ShortenTest(unittest.TestCase):

    def test_text_within_the_width_is_kept(self):
        self.assertEqual("a b", followups.shorten("a b", 3))

    def test_whitespace_runs_become_one_space(self):
        self.assertEqual("a b c", followups.shorten("a \n b\tc", 80))

    def test_a_cut_is_the_width_in_all_ellipsis_included(self):
        cut = followups.shorten("x" * 200, 10)
        self.assertEqual("x" * 7 + "...", cut)

    def test_the_default_width_is_what_chars(self):
        self.assertEqual(followups.WHAT_CHARS,
                         len(followups.shorten("x" * 200)))


class RunInOwnGroupTest(unittest.TestCase):

    def test_a_timeout_kills_the_children_the_script_started(self):
        with tempfile.TemporaryDirectory() as tmp:
            script = os.path.join(tmp, "wake.sh")
            pidfile = os.path.join(tmp, "child.pid")
            with open(script, "w", encoding="utf-8") as f:
                f.write('#!/bin/sh\nsleep 300 &\necho $! > "$1"\nwait\n')
            os.chmod(script, 0o755)
            with self.assertRaises(subprocess.TimeoutExpired):
                followups.run_in_own_group([script, pidfile], timeout=2)
            with open(pidfile, encoding="utf-8") as f:
                pid = int(f.read())
        # The call returns when the pipe closes, which the dying child does
        # before it is a zombie: its state then is R (or its /proc entry
        # vanishes under the read). Wait for the death itself: a pidfd is
        # readable once the process has exited (pidfd_open(2)).
        fd = pidfd_open(pid)
        if fd == -1:
            self.assertEqual(ctypes.get_errno(), errno.ESRCH)
            return  # dead and reaped already
        try:
            readable, _, _ = select.select([fd], [], [], 60)
        finally:
            os.close(fd)
        self.assertEqual([fd], readable, "the child outlived the timeout")
        try:
            with open("/proc/%d/stat" % pid, encoding="utf-8") as f:
                state = f.read().rsplit(")", 1)[1].split()[0]
        except (FileNotFoundError, ProcessLookupError):
            state = "gone"
        self.assertIn(state, ("gone", "Z"))

    def test_a_script_that_finishes_returns_status_and_output(self):
        self.assertEqual(
            (3, "hi\n"),
            followups.run_in_own_group(
                ["/bin/sh", "-c", "echo hi; exit 3"], timeout=30))


if __name__ == "__main__":
    unittest.main()
