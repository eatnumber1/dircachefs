# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A "test" for //formal:trace.bzl's tla_gate_trace_test that writes recorded
traces of the gate instead of running it: it copies each gate_recorded_*.jsonl
beside it into the directory $DCFS_BAZEL_GATE_TRACE_DIR names, under the name
without the prefix (gate_recorded_nested_run.jsonl becomes nested_run.jsonl).
The files are traces that //tools/agents:bazel_gate_test wrote (README.md,
"Trace validation of the gate"), with the process ids replaced by names. A
trace test of the model that needs no change of the gate. The -k filters the
tool passes are ignored.
"""
import os
import pathlib
import shutil
import sys

PREFIX = "gate_recorded_"


def main(argv):
    del argv  # the tool's -k filters select nothing: the files are fixed
    directory = pathlib.Path(os.environ["DCFS_BAZEL_GATE_TRACE_DIR"])
    for path in sorted(pathlib.Path(__file__).parent.glob(PREFIX + "*.jsonl")):
        shutil.copyfile(path, directory / path.name.removeprefix(PREFIX))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
