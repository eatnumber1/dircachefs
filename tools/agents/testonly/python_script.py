# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A fake program written in Python, for the tests that put one on a PATH or
hand one to the code under test as the program to run.

A `#!` line holds at most BINPRM_BUF_SIZE = 256 bytes, the `#!` included
(include/uapi/linux/binfmts.h of the pinned kernel); a longer one makes exec
fail with ENOEXEC. Under Bazel, sys.executable lies in the test's runfiles and
sandbox, and on CI's runner (/home/runner/.cache/bazel/_bazel_runner/<hash>/
sandbox/processwrapper-sandbox/N/execroot/...) that path made the line too
long: a fake that began `#!<sys.executable>` was not run, bazel_gate exited 1
with "[Errno 8] Exec format error", and Python's os.execvp took the ENOEXEC for
"try the next directory of PATH" and ran the real bazelisk (the first CI run
on GitHub, 2026-10-31).

So the fake is a link to a launcher, a binary (py_fake.cc), with its code and
its interpreter in files beside it: NAME -> the launcher, NAME.py, NAME.interp.
The code sees `NAME.py` as sys.argv[0] and `__file__`.
"""

import os
import sys

# The launcher, //tools/agents:py_fake: the runfiles tree holds it beside the
# directory this module is in (the BUILD rule of :python_script lists it as
# data), for a test and for a py_binary alike.
LAUNCHER = os.path.normpath(os.path.join(
    os.path.dirname(os.path.abspath(__file__)), os.pardir, "py_fake"))

# The length of an interpreter path that no `#!` line can hold: over the 256
# bytes of BINPRM_BUF_SIZE (see above), rounded up.
LONG_INTERPRETER_BYTES = 300
# One directory name of the path of long_interpreter; NAME_MAX is 255
# (include/uapi/linux/limits.h of the pinned kernel).
_COMPONENT = "d" * 60


def long_interpreter(directory):
    """The path of a symlink to sys.executable below `directory`, at least
    LONG_INTERPRETER_BYTES bytes long, so that a fake whose `#!` line names it
    is as unrunnable as on CI."""
    parts = [str(directory)]
    while len(os.path.join(*parts, "python")) < LONG_INTERPRETER_BYTES:
        parts.append(_COMPONENT)
    os.makedirs(os.path.join(*parts))
    link = os.path.join(*parts, "python")
    os.symlink(sys.executable, link)
    return link


def write_python_script(path, code, python=sys.executable):
    """Installs at `path` the fake program that runs the Python `code` with
    `python` (a link to the launcher, `path`.py and `path`.interp), and returns
    `path`."""
    stem = os.fspath(path)
    os.makedirs(os.path.dirname(stem), exist_ok=True)
    with open(stem + ".py", "w", encoding="utf-8") as f:
        f.write(code)
    with open(stem + ".interp", "w", encoding="utf-8") as f:
        f.write(python + "\n")
    os.symlink(LAUNCHER, stem)
    return path
