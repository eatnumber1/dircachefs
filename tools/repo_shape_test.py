# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Runs tools/repo_shape.py over the source tree, which is in the runfiles."""

import unittest

import repo_shape


class RepoShapeTest(unittest.TestCase):

    def test_every_python_file_parses(self):
        self.assertEqual([], repo_shape.python_parses("."))


if __name__ == "__main__":
    unittest.main()
