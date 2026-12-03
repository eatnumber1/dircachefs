# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The Tcl built from the pinned source (third_party/tcl/README.md) runs.

What SQLite's test fixture needs of Tcl: 8.5 or later (F279: main.mk's
has_tclsh85), threads (the thread tests), zlib (the bundled one) and its
script library, which the static binary finds through TCL_LIBRARY.

Usage: tclsh_test.py TCLSH LIBRARY/init.tcl
"""

import os
import struct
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
        # parray is autoloaded from the script library's tclIndex, so it is
        # not among the commands until auto_load defines it.
        self.assertEqual(tcl("puts [auto_load parray]"), "1")

    # What SQLite's generator scripts (tool/mksqlite3h.tcl and the others) do
    # with Tcl: one test each, so a crash names the operation.
    def test_exec_of_a_program_and_its_output(self):
        self.assertEqual(tcl("puts [exec /bin/echo hi]"), "hi")

    def test_exec_with_output_to_a_file(self):
        self.assertEqual(tcl(
            "set f [file join [pwd] t-[clock millisec]]; "
            "exec /bin/echo hi > $f; set c [open $f rb]; puts [read $c]; "
            "close $c; file delete -force $f"), "hi")

    def test_clock_and_rand(self):
        self.assertEqual(tcl(
            "puts [expr {[clock millisec] > 0}]; "
            "puts [expr {int(rand()*100000000000) >= 0}]"), "1\n1")

    def test_file_normalize_cd_and_read(self):
        self.assertEqual(tcl(
            "set d [file normalize /tmp/../tmp]; cd $d; puts [pwd]"), "/tmp")

    def test_format_of_a_version(self):
        self.assertEqual(tcl(
            'puts [eval format "%d%03d%03d" [split 3.53.4 .]]'), "3053004")

    def test_static_executable_has_no_dynamic_loader_dependency(self):
        # No PT_INTERP program header means no dynamic loader: read the ELF
        # header instead of running the host's `file`.
        with open(TCLSH, "rb") as f:
            data = f.read(1 << 16)
        self.assertEqual(data[:4], b"\x7fELF")
        self.assertEqual(data[4], 2)  # ELFCLASS64
        phoff, = struct.unpack_from("<Q", data, 32)
        phentsize, phnum = struct.unpack_from("<HH", data, 54)
        types = [struct.unpack_from("<I", data, phoff + i * phentsize)[0]
                 for i in range(phnum)]
        self.assertNotIn(3, types)  # PT_INTERP


if __name__ == "__main__":
    unittest.main()
