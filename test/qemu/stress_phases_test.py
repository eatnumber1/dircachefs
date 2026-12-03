#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Self-check stress.sh's actual phase order and single-file verdict."""

import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest


STRESS, TESTUTIL, BUSYBOX = (Path(arg).resolve() for arg in sys.argv[1:4])
del sys.argv[1:4]


class StressPhasesTest(unittest.TestCase):
    def test_fsx_runs_before_fsstress(self):
        # fsx must see the fresh filesystem's free space: fsstress's ENOSPC
        # workload would consume it first.
        script = STRESS.read_text()
        self.assertLess(script.index('"$FSX" -N'),
                        script.index('"$FSSTRESS" -d'),
                        "fsx inherits fsstress space consumption")

    def test_missing_compared_files_fail(self):
        # Extract the production verdict, including the old faulty form, so
        # the regression fails on main rather than testing a duplicate check.
        verdict = re.search(
            r'^if (?:\[ "\$\(md5sum|"\$TESTUTIL" compare-files).*?^fi$',
            STRESS.read_text(), re.MULTILINE | re.DOTALL)
        self.assertIsNotNone(verdict)
        with tempfile.TemporaryDirectory() as work:
            env = dict(os.environ, MNT=work, SRC=work, TESTUTIL=str(TESTUTIL))
            result = subprocess.run(
                [str(BUSYBOX), "sh", "-c",
                 'pass() { echo PASS; }; fail() { echo FAIL; };\n'
                 + verdict.group()], env=env, capture_output=True, text=True,
                check=True)
        self.assertEqual(result.stdout.strip(), "FAIL", result.stderr)


if __name__ == "__main__":
    unittest.main()
