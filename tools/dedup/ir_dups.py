# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""`bazel run //tools/dedup:ir_dups -- --out FILE`: copies the report of
duplicate function groups over //dcfs and //bench (built by Bazel, one action
per source file, see ir.bzl) to FILE.

`bazel run` runs the binary with its runfiles and sets the environment
variable BUILD_WORKING_DIRECTORY to the directory `bazel run` was called
from, so a relative FILE is the caller's. Source: the Bazel user manual,
"Running executables":
https://bazel.build/docs/user-manual#running-executables
The report argument is a path made by `$(rootpath ...)` in BUILD.bazel:
https://bazel.build/reference/be/make-variables
(These pages were not re-read when this was written.)
"""

import argparse
import os
import shutil


def main(argv, env):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--report", required=True, help="the built report")
    parser.add_argument("--out", required=True, help="where to write it")
    args = parser.parse_args(argv)
    out = os.path.join(env.get("BUILD_WORKING_DIRECTORY", ""), args.out)
    shutil.copyfile(args.report, out)


if __name__ == "__main__":
    import sys
    main(sys.argv[1:], os.environ)
