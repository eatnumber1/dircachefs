# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for priority_class: the class of a coordinator."""

import os
import tempfile
import unittest

import priority_class

ROSTER = ("| tests | Hoare (was foreman-8) |\n"
          "| quota | Erlang (foreman-20) |\n"
          "| tooling | Hopper (was foreman-5) |\n")


class PriorityClassTest(unittest.TestCase):

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.roster = os.path.join(temp.name, "efforts.md")
        self.table = os.path.join(temp.name, "classes.toml")
        with open(self.roster, "w", encoding="utf-8") as f:
            f.write(ROSTER)
        with open(self.table, "w", encoding="utf-8") as f:
            f.write('class1 = ["Hoare"]\nclass2 = ["Hopper"]\n'
                    'class3 = ["Erlang"]\n')

    def of(self, state, **kwargs):
        return priority_class.state_class(
            state, kwargs.get("classes", self.table), self.roster)

    def test_a_session_file_has_the_class_of_the_name_the_roster_gives(self):
        self.assertEqual(self.of("/s/foreman-8.session.json"), 1)
        self.assertEqual(self.of("/s/foreman-5.session.json"), 2)
        self.assertEqual(self.of("/s/foreman-20.session.json"), 3)

    def test_a_coordinator_the_roster_does_not_name_is_class_3(self):
        self.assertEqual(self.of("/s/foreman-99.session.json"), 3)
        self.assertEqual(self.of("/s/hamming.json"), 3)

    def test_a_table_that_cannot_be_read_is_class_3(self):
        missing = os.path.join(os.path.dirname(self.table), "none.toml")

        self.assertEqual(
            self.of("/s/foreman-8.session.json", classes=missing), 3)

    def test_a_list_that_is_not_names_cannot_be_read(self):
        with open(self.table, "w", encoding="utf-8") as f:
            f.write('class1 = [1]\n')

        with self.assertRaises(ValueError):
            priority_class.read_classes(self.table)
        self.assertEqual(self.of("/s/foreman-8.session.json"), 3)

    def test_a_name_in_two_lists_is_in_the_later_one(self):
        with open(self.table, "w", encoding="utf-8") as f:
            f.write('class1 = ["Hoare"]\nclass3 = ["Hoare"]\n')

        self.assertEqual(self.of("/s/foreman-8.session.json"), 3)

    def test_the_checked_in_table_has_backus_in_class_1(self):
        # Main, 2026-11-27 (F552): mechanization went unserved in class 2
        # under pacing, and its backlog is what cuts review rounds.
        table = priority_class.read_classes(priority_class.DEFAULT_CLASSES)

        self.assertEqual(priority_class.class_of("Backus", table), 1)


if __name__ == "__main__":
    unittest.main()
