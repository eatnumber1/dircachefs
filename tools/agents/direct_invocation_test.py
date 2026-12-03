# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Runs the scripts a wrapper starts as `python3 -I script`, the same way.

Isolated mode leaves the script's own directory off sys.path, so a sibling
import that the script does not arrange for itself fails there and only
there. russ's wake wrapper runs wake_orchestrator.py this way.
"""

import os
import re
import subprocess
import sys
import tempfile
import unittest

import foreman
import wake_orchestrator

AGENTS_DIR = os.path.dirname(os.path.abspath(foreman.__file__))

# The list of scripts is README.md's: every script a `python3 -I
# tools/agents/X.py` command there names, the form the briefs and the hook
# and wrapper configurations use. A new script documented that way is covered
# without anyone editing this file. (Rejected: a marker comment in each
# script. A script nobody marked is the one that goes unnoticed, which is how
# merge_lane.py, setup_lane.py and quota_reading.py broke; a README command is
# what an agent is told to run.)
COMMAND = re.compile(r"python3 -I\s+\S*?tools/agents/(\w+\.py)")

# Scripts that cannot be started with `--help`, with the arguments that start
# them to the point of imports instead and why. Each runs with an empty HOME,
# an empty directory as PATH and the empty directory as cwd, so it reaches no
# meter, no network and no repository. A script that fails with `--help` and
# is not here fails the test.
NO_OP = {
    "quota_reading.py": (
        [], {1},
        "takes no arguments and rejects --help (usage: quota_reading (no "
        "arguments), exit 2); with no arguments and no meter on PATH every "
        "pool reads unreadable, which is exit 1"),
    "agent_guard.py": (
        [], {2},
        "reads the hook on stdin and rejects --help; with empty stdin it "
        "has no answer and fails closed, which is exit 2"),
    "bash_guard.py": (
        [], {2},
        "reads the hook on stdin and ignores its arguments; with empty "
        "stdin it has no answer and fails closed, which is exit 2 (F813)"),
}


def readme_scripts():
    with open(os.path.join(AGENTS_DIR, "README.md"), encoding="utf-8") as f:
        return sorted(set(COMMAND.findall(f.read())))


class DirectInvocationTest(unittest.TestCase):

    def test_readme_lists_scripts(self):
        scripts = readme_scripts()
        self.assertGreater(len(scripts), 0, "README.md names no script")
        for script in ("merge_lane.py", "setup_lane.py", "quota_reading.py",
                       "wake_orchestrator.py", "foreman.py", "land.py"):
            self.assertIn(script, scripts)
        for script in NO_OP:
            self.assertIn(script, scripts, "stale NO_OP entry")

    def test_scripts_start_under_isolated_python(self):
        wake_dir = os.path.dirname(os.path.abspath(wake_orchestrator.__file__))
        self.assertEqual(AGENTS_DIR, wake_dir)
        for script in readme_scripts():
            path = os.path.join(AGENTS_DIR, script)
            args, codes, _ = NO_OP.get(script, (["--help"], {0}, None))
            with self.subTest(script=script):
                self.assertTrue(os.path.exists(path), path)
                with tempfile.TemporaryDirectory() as cwd:
                    res = subprocess.run(
                        [sys.executable, "-I", path] + args,
                        cwd=cwd,
                        # The wake script reads ~ for its switch and log.
                        env={"HOME": cwd, "PATH": cwd},
                        stdin=subprocess.DEVNULL,
                        capture_output=True,
                        text=True,
                    )
                self.assertNotIn("Traceback", res.stderr)
                self.assertNotIn("ModuleNotFoundError", res.stderr)
                self.assertIn(
                    res.returncode, codes,
                    "%s %s exited %d, not %s: make `--help` print usage and "
                    "exit 0, or add the script to NO_OP in this test with "
                    "arguments that start it to the point of imports, the "
                    "exit codes they give and the reason\n%s"
                    % (script, " ".join(args), res.returncode,
                       sorted(codes), res.stderr))


if __name__ == "__main__":
    unittest.main()
