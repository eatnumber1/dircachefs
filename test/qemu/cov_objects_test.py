# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Host self-check of coverage objects in qemu_cc_test.bzl and qemu_test.bzl.

Under `bazel coverage` the guest's profile of a binary the test starts is
exported only if that binary is named among the objects of the run
(coverage_data and coverage_args in test/qemu/coverage.bzl). So qemu_cc_test
must take the binaries as `cov_objects` and pass them on, and
a test that runs a helper binary must list it there. Without that, the
helper's lines are in no coverage report.

The files are given on the command line as macro=<path> and
qemu_macro=<path> (qemu_test.bzl).
"""

import sys
import unittest

MACRO = ""  # set from the command line: macro=<qemu_cc_test.bzl>
QEMU_MACRO = ""  # set from the command line: qemu_macro=<qemu_test.bzl>


def read(path):
    with open(path) as f:
        return f.read()


class CovObjectsTest(unittest.TestCase):
    # The macro file is long: a failure says what is missing, not the file.
    longMessage = False

    def test_read_attribution_coverage_uses_checked_daemon(self):
        # A sandboxed host py_test cannot run bazel query, so match text here.
        # The generated sh_test's select() exposes coverage data and arguments
        # to bazel query --output=build outside this test.
        macro = read(QEMU_MACRO)
        self.assertRegex(
            macro,
            r'checked_initramfs\s*=\s*\(\s*":initramfs_checked",\s*'
            r'":initramfs_read_attribution"\s*,?\s*\)')
        self.assertRegex(
            macro,
            r'"//dcfs:main_static_checked"\s+if\s+'
            r'o\s*==\s*"//dcfs:main_static"\s+and\s+'
            r'initramfs\s+in\s+checked_initramfs\s+else\s+o')

    def test_macro_takes_cov_objects(self):
        self.assertRegex(
            read(MACRO), r"(?m)^        cov_objects = \[\],$",
            "qemu_cc_test takes no cov_objects parameter")

    def test_macro_gives_them_to_the_coverage_run(self):
        macro = read(MACRO)
        for fn in ("coverage_data", "coverage_args"):
            self.assertIn(
                fn + '([":" + bin_name] + dcfs_label + cov_objects)', macro,
                fn + " is not given cov_objects after the test binary and "
                "dcfs")


if __name__ == "__main__":
    for prefix in ("macro=", "qemu_macro="):
        value = next(a for a in sys.argv if a.startswith(prefix))
        if prefix == "macro=":
            MACRO = value[len(prefix):]
        else:
            QEMU_MACRO = value[len(prefix):]
    sys.argv = [a for a in sys.argv
                if not a.startswith(("macro=", "qemu_macro="))]
    unittest.main()
