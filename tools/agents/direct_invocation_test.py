# SPDX-License-Identifier: MIT
"""Runs the scripts a wrapper starts as `python3 -I script`, the same way.

Isolated mode leaves the script's own directory off sys.path, so a sibling
import that the script does not arrange for itself fails there and only
there. russ's wake wrapper runs wake_orchestrator.py this way.
"""

import os
import subprocess
import sys
import tempfile
import unittest

import foreman
import wake_orchestrator

AGENTS_DIR = os.path.dirname(os.path.abspath(foreman.__file__))
SCRIPTS = [
    "wake_orchestrator.py", "foreman_session.py", "foreman.py",
    "merge_lane.py", "setup_lane.py", "quota_reading.py",
]


class DirectInvocationTest(unittest.TestCase):

    def test_scripts_start_under_isolated_python(self):
        wake_dir = os.path.dirname(os.path.abspath(wake_orchestrator.__file__))
        self.assertEqual(AGENTS_DIR, wake_dir)
        for script in SCRIPTS:
            path = os.path.join(AGENTS_DIR, script)
            with self.subTest(script=script):
                self.assertTrue(os.path.exists(path), path)
                with tempfile.TemporaryDirectory() as cwd:
                    res = subprocess.run(
                        [sys.executable, "-I", path, "--help"],
                        cwd=cwd,
                        # The wake script reads ~ for its switch and log.
                        env={"HOME": cwd, "PATH": os.environ["PATH"]},
                        stdin=subprocess.DEVNULL,
                        capture_output=True,
                        text=True,
                    )
                # --help is not every script's argument; what the test pins
                # is that the interpreter got past the imports.
                self.assertNotIn("Traceback", res.stderr)
                self.assertNotIn("ModuleNotFoundError", res.stderr)


if __name__ == "__main__":
    unittest.main()
