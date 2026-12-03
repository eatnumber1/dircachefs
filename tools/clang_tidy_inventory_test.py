# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The clang-tidy check inventory lists every check of the pinned binary.

Arguments: tidy=PATH (the pinned clang-tidy), table=PATH (the inventory),
config=PATH (.clang-tidy) and fixtures=DIR (tools/testdata/
clang_tidy_inventory, the known-bad and known-good tables).
"""

import os
import subprocess
import sys
import unittest

import clang_tidy_inventory as inventory

ARGS = {}


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def list_checks(*tidy_args):
    """The check names `clang-tidy --list-checks` prints."""
    result = subprocess.run([ARGS["tidy"], "--list-checks", *tidy_args],
                            capture_output=True, text=True, check=True)
    return set(inventory.parse_checks(result.stdout))


def fixture_problems(table, not_enabled=()):
    fixtures = ARGS["fixtures"]
    enabled = set(inventory.parse_checks(read(os.path.join(fixtures,
                                                            "enabled.txt"))))
    return inventory.problems(
        inventory.parse_checks(read(os.path.join(fixtures, "checks.txt"))),
        read(os.path.join(fixtures, table)),
        enabled - set(not_enabled),
        inventory.explicit_checks(read(os.path.join(fixtures,
                                                     "tidy_config.yaml"))))


class PinnedBinaryTest(unittest.TestCase):

    def test_table_lists_every_check_of_the_pinned_clang_tidy(self):
        config = read(ARGS["config"])
        found = inventory.problems(
            list_checks("-checks=*", "--config={}"),
            read(ARGS["table"]),
            list_checks("--config-file=" + ARGS["config"]),
            inventory.explicit_checks(config))
        if found:
            self.fail("\n" + "\n".join(found))


class FixtureTest(unittest.TestCase):

    def test_a_table_that_agrees_is_accepted(self):
        self.assertEqual([], fixture_problems("good.md"))

    def test_a_table_that_marks_a_check_to_enable_is_accepted(self):
        self.assertEqual([], fixture_problems(
            "to_enable.md", ["abseil-string-find-startswith"]))

    def test_a_table_missing_a_check_is_refused(self):
        found = fixture_problems("missing_check.md")
        self.assertEqual(1, len(found), found)
        self.assertIn("bugprone-use-after-move", found[0])
        self.assertIn("no row", found[0])

    def test_a_row_naming_no_check_is_refused(self):
        found = fixture_problems("extra_row.md")
        self.assertEqual(1, len(found), found)
        self.assertIn("google-no-such-check", found[0])

    def test_an_off_check_with_no_reason_is_refused(self):
        found = fixture_problems("off_without_reason.md")
        self.assertEqual(1, len(found), found)
        self.assertIn("objc-assert-equals is off with no reason", found[0])

    def test_a_state_that_disagrees_with_the_config_is_refused(self):
        found = fixture_problems("wrong_state.md")
        self.assertEqual(2, len(found), found)
        self.assertIn("does not name it", found[0])

    def test_an_unknown_state_is_refused(self):
        found = fixture_problems("unknown_state.md")
        self.assertEqual(1, len(found), found)
        self.assertIn("'maybe'", found[0])

    def test_a_check_enabled_while_marked_off_is_refused(self):
        found = inventory.problems(
            ["bugprone-use-after-move"],
            "| `bugprone-use-after-move` | off | No. |\n",
            {"bugprone-use-after-move"}, set())
        self.assertEqual(1, len(found), found)
        self.assertIn("enables it", found[0])


def main():
    rest = [sys.argv[0]]
    for arg in sys.argv[1:]:
        key, sep, value = arg.partition("=")
        if sep and key in ("tidy", "table", "config", "fixtures"):
            ARGS[key] = value
        else:
            rest.append(arg)
    unittest.main(argv=rest)


if __name__ == "__main__":
    main()
