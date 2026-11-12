# SPDX-License-Identifier: MIT
"""Self-check of qemu_cc_test's cov_objects on the host.

Under `bazel coverage` the guest's profile of a binary the test starts is
exported only if that binary is named among the objects of the run
(coverage_data and coverage_args in test/qemu/coverage.bzl). So qemu_cc_test
must take the binaries as `cov_objects` and pass them on, and a test that runs
lane_sandbox_launcher_static must list it there. Without that, the launcher's
lines are in no coverage report.

The files are given on the command line as macro=<path> agents_build=<path>.
"""

import re
import sys
import unittest

MACRO = ""  # set from the command line: macro=<qemu_cc_test.bzl>
AGENTS_BUILD = ""  # set from the command line: agents_build=<BUILD.bazel>
QEMU_MACRO = ""  # set from the command line: qemu_macro=<qemu_test.bzl>

LAUNCHER = ":lane_sandbox_launcher_static"


def read(path):
    with open(path) as f:
        return f.read()


class CovObjectsTest(unittest.TestCase):
    # The macro file is long: a failure says what is missing, not the file.
    longMessage = False

    def test_read_attribution_coverage_uses_checked_daemon(self):
        # Coverage object selection is macro-local, unavailable to bazel query.
        macro = read(QEMU_MACRO)
        self.assertIn(
            'initramfs in (":initramfs_checked", '
            '":initramfs_read_attribution")', macro)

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

    def test_tests_that_run_the_launcher_list_it(self):
        # The qemu_cc_test( ... ) rules: each starts at column 0 and ends at
        # the first line that is only ")".
        rules = re.findall(
            r"(?ms)^qemu_cc_test\(\n(.*?)^\)$", read(AGENTS_BUILD))
        running = {}
        for rule in rules:
            data = re.search(r"(?ms)^    data = \[(.*?)\]", rule)
            if data is None or LAUNCHER not in data.group(1):
                continue
            name = re.search(r'^    name = "(.*)",$', rule, re.M).group(1)
            running[name] = (
                '    cov_objects = ["%s"],\n' % LAUNCHER) in rule
        # The two tests that run the launcher: lane_sandbox_launcher_test and
        # lane_sandbox_guest_test.
        # The exact set, not a count, so a renamed or dropped rule fails too.
        self.assertEqual(
            {"lane_sandbox_launcher_test", "lane_sandbox_guest_test"},
            set(running), running)
        self.assertEqual({}, {n: c for n, c in running.items() if not c})


if __name__ == "__main__":
    for prefix in ("macro=", "agents_build=", "qemu_macro="):
        value = next(a for a in sys.argv if a.startswith(prefix))
        if prefix == "macro=":
            MACRO = value[len(prefix):]
        elif prefix == "agents_build=":
            AGENTS_BUILD = value[len(prefix):]
        else:
            QEMU_MACRO = value[len(prefix):]
    sys.argv = [a for a in sys.argv
                if not a.startswith(("macro=", "agents_build=", "qemu_macro="))]
    unittest.main()
