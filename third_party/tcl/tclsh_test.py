# SPDX-License-Identifier: MIT
"""The Tcl built from the pinned source (third_party/tcl/README.md) runs.

What SQLite's test fixture needs of Tcl: 8.5 or later (F279: main.mk's
has_tclsh85), threads (the thread tests), zlib (the bundled one) and its
script library, which the static binary finds through TCL_LIBRARY.

Usage: tclsh_test.py TCLSH LIBRARY/init.tcl
"""

import os
import subprocess
import sys
import unittest

TCLSH = os.path.abspath(sys.argv[1])
LIBRARY = os.path.dirname(os.path.abspath(sys.argv[2]))
del sys.argv[1:]


def tcl(script):
    env = dict(os.environ, TCL_LIBRARY=LIBRARY)
    out = subprocess.run([TCLSH], input=script, env=env, check=True,
                         capture_output=True, text=True).stdout
    return out.strip()


class TclshTest(unittest.TestCase):
    def test_arithmetic(self):
        self.assertEqual(tcl("puts [expr {1 + 2}]"), "3")

    def test_pinned_version(self):
        self.assertEqual(tcl("puts [info patchlevel]"), "8.6.18")

    def test_threaded(self):
        self.assertEqual(tcl("puts $tcl_platform(threaded)"), "1")

    def test_bundled_zlib(self):
        self.assertEqual(tcl("puts [zlib crc32 hello]"), "907060870")

    def test_script_library_is_found(self):
        self.assertEqual(tcl("puts [lindex [lsort [info commands parray]] 0]"),
                         "parray")

    def test_static_executable_has_no_dynamic_loader_dependency(self):
        out = subprocess.run(["file", "-L", TCLSH], capture_output=True,
                             text=True).stdout
        self.assertIn("statically linked", out)


if __name__ == "__main__":
    unittest.main()
