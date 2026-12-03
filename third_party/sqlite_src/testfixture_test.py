# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The test fixture built from the pinned tree runs SQLite's own test files.

On the host and in a scratch directory: it needs neither root nor a kernel.
The dcfs runs are the guest test of slice 2 (not yet written).

Usage: testfixture_test.py TESTFIXTURE TCL_LIBRARY/init.tcl test/select1.test
"""

import os
import re
import subprocess
import sys
import tempfile
import unittest

FIXTURE = os.path.abspath(sys.argv[1])
LIBRARY = os.path.dirname(os.path.abspath(sys.argv[2]))
SELECT1 = os.path.abspath(sys.argv[3])
del sys.argv[1:]


def run(args, cwd):
    env = dict(os.environ, TCL_LIBRARY=LIBRARY)
    return subprocess.run([FIXTURE] + args, cwd=cwd, env=env, text=True,
                          capture_output=True, timeout=600)


class TestfixtureTest(unittest.TestCase):
    def test_reports_the_pinned_version(self):
        with tempfile.TemporaryDirectory() as d:
            script = os.path.join(d, "v.tcl")
            with open(script, "w", encoding="utf-8") as f:
                f.write("sqlite3 db :memory:\nputs [db eval "
                        "{select sqlite_version()}]\n")
            r = run([script], d)
        self.assertEqual((r.returncode, r.stdout.strip()), (0, "3.53.4"),
                         r.stderr)

    def test_runs_a_real_test_file_to_zero_errors(self):
        with tempfile.TemporaryDirectory() as d:
            r = run([SELECT1], d)
        m = re.search(r"^(\d+) errors out of (\d+) tests", r.stdout, re.M)
        # A run that printed no summary, or ran no test, is no answer.
        self.assertIsNotNone(m, r.stdout[-500:] + r.stderr[-500:])
        self.assertEqual((r.returncode, m.group(1)), (0, "0"))
        self.assertGreater(int(m.group(2)), 100)


if __name__ == "__main__":
    unittest.main()
