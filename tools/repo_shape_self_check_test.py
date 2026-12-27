# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Runs tools/repo_shape.py over fixture trees."""

import os
import subprocess
import sys
import tempfile
import unittest

import repo_shape


def write(root, path, text=""):
    full = os.path.join(root, path)
    os.makedirs(os.path.dirname(full), exist_ok=True)
    with open(full, "w", encoding="utf-8") as f:
        f.write(text)


class PythonParsesTest(unittest.TestCase):
    """python_parses, from the command line."""

    def outcome(self, text):
        with tempfile.TemporaryDirectory() as root:
            write(root, "tools/repo_shape_python_files.txt",
                  "# known\ntools/a.py\n//tools:a_lib\n")
            write(root, "tools/a.py", text)
            done = subprocess.run(
                [sys.executable, "-I", repo_shape.__file__, root],
                capture_output=True, text=True, check=False)
        return done.returncode, done.stdout

    def test_a_file_that_parses_is_clean(self):
        self.assertEqual((0, ""), self.outcome("import lib\n"))

    def test_a_file_that_does_not_parse_is_refused(self):
        code, out = self.outcome("import lib\ndef (:\n")
        self.assertEqual(1, code, out)
        self.assertEqual(
            "tools/a.py: does not parse as Python; fix: make it valid "
            "Python; see docs/rules/style/freeze-python.md\n", out)


if __name__ == "__main__":
    unittest.main()
