# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A blocked child must not hide the trace validator's current phase.

F941/Main 388: FIFOs place observations before child completion, without a
speed-dependent assertion or sleep. The fake JVM tests diagnostics, not TLC.
"""

import os
import pathlib
import subprocess
import tempfile
import unittest


class ProgressTest(unittest.TestCase):
    def test_blocked_unit_and_tlc_children_leave_immediate_diagnostics(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            ready = root / "ready"
            release = root / "release"
            os.mkfifo(ready)
            os.mkfifo(release)
            wait = (f"with open({str(ready)!r}, 'w') as stream:\n"
                    "    stream.write('ready\\n')\n"
                    f"with open({str(release)!r}) as stream:\n"
                    "    stream.read(1)\n")
            child = root / "unit"
            child.write_text(
                "#!/usr/bin/python3\nimport os, pathlib\n"
                "print('unit output before wait', flush=True)\n" + wait +
                "trace = pathlib.Path(\n"
                "    os.environ['DCFS_BAZEL_GATE_TRACE_DIR'])\n"
                "(trace / 'one.jsonl').write_text('{\"ev\":\"launch\"}\\n')\n",
                encoding="utf-8")
            child.chmod(0o700)
            java = root / "java"
            java.write_text(
                "#!/usr/bin/python3\n" + wait +
                "print('<T_Launch line 1, col 1 to line 1, col 2 of module '"
                "'GateTrace>: 1:1')\n"
                "print('The depth of the complete state graph search is 2.')\n",
                encoding="utf-8")
            java.chmod(0o700)
            (root / "gate.tla").write_text(
                "Step(s) ==\n    Launch(s)\nOutside(s) == FALSE\n"
                "Next == \\E s \\in Sups : Step(s) \\/ Outside(s)\n",
                encoding="utf-8")
            (root / "GateTrace.tla").write_text("T_Launch == TRUE\n",
                                               encoding="utf-8")
            actions = root / "actions"
            actions.write_text("Launch T_Launch\n", encoding="utf-8")
            options = root / "options"
            options.write_text(
                f"test={child}\njava={java}\nclasspath=unused\n"
                f"spec_dir={root}\nactions={actions}\n", encoding="utf-8")
            output = root / "output"
            with output.open("w", encoding="utf-8") as log:
                with subprocess.Popen(
                        ["tools/gate_trace_validate_tool"], stdout=log,
                        stderr=log, env=dict(os.environ,
                            DCFS_GATE_TRACE_OPTIONS=str(options),
                            TEST_TMPDIR=str(root))) as process:
                    snapshots = []
                    for _ in ("unit", "tlc"):
                        with ready.open(encoding="utf-8") as stream:
                            stream.readline()
                        snapshots.append(output.read_text(encoding="utf-8"))
                        with release.open("w", encoding="utf-8") as stream:
                            stream.write("x")
                    status = process.wait()
            self.assertEqual(status, 0, output.read_text(encoding="utf-8"))
            self.assertIn("running test:", snapshots[0])
            self.assertIn("unit output before wait", snapshots[0])
            self.assertIn("checking trace: one (1 events)", snapshots[1])


if __name__ == "__main__":
    unittest.main()
