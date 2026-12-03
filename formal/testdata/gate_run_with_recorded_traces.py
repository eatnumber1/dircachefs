# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A "test" for //formal:trace.bzl's tla_gate_trace_test: it copies each
gate_recorded_*.jsonl beside it into the directory $DCFS_BAZEL_GATE_TRACE_DIR
names (under the name without the prefix), then runs
//tools/agents:bazel_gate_test, which writes its own traces there. The recorded
files are traces of real runs of tools/agents/bazel_gate.py (formal/README.md,
"Real traces of the gate"), with the process ids replaced by names; checking
them beside the unit tests' traces keeps the check of the model's actions whole
(every action of the trace spec taken by some trace). The arguments go to the
unit test. The working directory is the runfiles (the rule's paths are).
"""
import os
import pathlib
import shutil
import subprocess
import sys

PREFIX = "gate_recorded_"
UNIT_TEST = "tools/agents/bazel_gate_test"


def main(argv):
    directory = pathlib.Path(os.environ["DCFS_BAZEL_GATE_TRACE_DIR"])
    for path in sorted(pathlib.Path(__file__).parent.glob(PREFIX + "*.jsonl")):
        shutil.copyfile(path, directory / path.name.removeprefix(PREFIX))
    return subprocess.run([UNIT_TEST] + argv, check=False).returncode


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
