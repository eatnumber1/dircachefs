# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for followups.py: the reader of the follow-up rows."""

import os
import tempfile
import unittest

import followups

HEADER = "id\tdate\towner\ttrigger\twhat\tstatus\n"


def row(id_, trigger, owner="Product", status="open", what="do it"):
    return "\t".join([id_, "2026-10-23", owner, trigger, what, status]) + "\n"


def parsed(*rows):
    found, problems = followups.parse(HEADER + "".join(rows))
    assert not problems, problems
    return found


class ParseTest(unittest.TestCase):

    def problems(self, *rows, header=HEADER):
        return followups.parse(header + "".join(rows))[1]

    def test_a_good_file_has_a_dict_per_row(self):
        found, problems = followups.parse(
            HEADER + row("F1", "merged:25.71", what="triage"))
        self.assertEqual([], problems)
        self.assertEqual(
            [dict(id="F1", date="2026-10-23", owner="Product",
                  trigger="merged:25.71", what="triage", status="open")],
            found)

    def test_free_text_is_a_trigger(self):
        for text in ("next brief", "25.71 fact-check merged",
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

    def test_an_open_row_has_one_owner_who_exists(self):
        for owner in ("Integration", "Product", "Mechanization", "russ"):
            for status in ("", "open", "open; half done"):
                with self.subTest(owner=owner, status=status):
                    self.assertEqual([], self.problems(
                        row("F1", "now", owner=owner, status=status)))
        for owner in ("Main", "Hopper (tooling)", "Product, Mechanization",
                      "product", "Product "):
            for status in ("", "open"):
                with self.subTest(owner=owner, status=status):
                    problems = self.problems(
                        row("F1", "now", owner=owner, status=status))
                    self.assertEqual(1, len(problems), problems)
                    self.assertIn(
                        "owner %r of an open row is not one of Integration, "
                        "Product, Mechanization, russ" % owner, problems[0])

    def test_a_closed_row_keeps_the_owner_it_had(self):
        self.assertEqual([], self.problems(
            row("F1", "now", owner="Hopper (tooling)", status="done")))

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


class IsOpenTest(unittest.TestCase):

    def test_a_row_is_open_when_its_status_is_empty_or_starts_open(self):
        for status in ("", "open", "Open (waiting)"):
            with self.subTest(status=status):
                self.assertTrue(followups.is_open(
                    parsed(row("F1", "now", status=status))[0]))

    def test_a_row_is_not_open_when_its_status_is_done(self):
        self.assertFalse(followups.is_open(
            parsed(row("F1", "now", status="done"))[0]))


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
