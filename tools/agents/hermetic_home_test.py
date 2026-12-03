# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for hermetic_home.py, the fixture that keeps the credit ledger
tests off the real HOME (plan step F633)."""

import getpass
import os
import unittest

import hermetic_home


class HermeticHomeTest(unittest.TestCase):
    """The fixture itself."""

    def test_home_is_a_directory_the_module_owns_and_nothing_wrote_to(self):
        hermetic_home.set_up_module()
        try:
            self.assertEqual(os.listdir(os.environ["HOME"]), [])
            # "~user" is the account's own home, whatever $HOME says.
            self.assertNotEqual(
                os.environ["HOME"],
                os.path.expanduser("~" + getpass.getuser()))
        finally:
            hermetic_home.tear_down_module()

    def test_a_write_under_home_fails_the_module(self):
        hermetic_home.set_up_module()
        home = os.environ["HOME"]
        open(os.path.join(home, "stray"), "w", encoding="utf-8").close()

        with self.assertRaisesRegex(AssertionError, "stray"):
            hermetic_home.tear_down_module()

        self.assertFalse(os.path.exists(home))


if __name__ == "__main__":
    unittest.main()
