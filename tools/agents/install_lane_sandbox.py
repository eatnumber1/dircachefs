# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Installs lane_sandbox_launcher and its pinned bubblewrap where no lane
sandbox can write, for foreman.py's default wrap (deploy note, item 15: a
launcher a sandbox can write runs later runs unwrapped):
HOME/foreman.LANE_SANDBOX_INSTALL_DIR, which the launcher hides and no
sandbox binds. A launcher in bazel-bin, or a bubblewrap in its
runfiles, lies in the shared output base, which every sandbox writes, so a
worker could replace it with one that runs unwrapped.

Usage: bazel run //tools/agents:install_lane_sandbox [-- --dest DIR]

The BUILD rule passes the two programs (the static launcher, which a copy can
run without runfiles or a library of the output base, and the Alpine
bubblewrap-static that //third_party/alpine:bwrap_test verifies). Each is
copied, not linked, under the names foreman looks for
(foreman.LANE_SANDBOX_LAUNCHER_NAME and LANE_SANDBOX_BWRAP_NAME). Run it
again after a change to the launcher: foreman never rebuilds it.
"""

import argparse
import os
import shutil
import sys
import tempfile

import foreman


def install_one(source, dest_dir, name):
    """Copies `source` to dest_dir/name, mode 0755; returns that path.

    The copy is written beside its name and renamed over it: os.replace
    ("If successful, the renaming will be an atomic operation (this is a
    POSIX requirement)", Python's os documentation), so a run that starts
    the launcher meanwhile runs the old one or the new one, never a part.
    """
    target = os.path.join(dest_dir, name)
    fd, temporary = tempfile.mkstemp(dir=dest_dir, prefix=f".{name}.")
    try:
        with os.fdopen(fd, "wb") as out, open(source, "rb") as src:
            shutil.copyfileobj(src, out)
        os.chmod(temporary, 0o755)
        os.replace(temporary, target)
    except BaseException:
        os.unlink(temporary)
        raise
    return target


def install(launcher, bwrap, dest_dir):
    """Installs the two programs in dest_dir; returns their paths."""
    os.makedirs(dest_dir, mode=0o755, exist_ok=True)
    return (install_one(launcher, dest_dir,
                        foreman.LANE_SANDBOX_LAUNCHER_NAME),
            install_one(bwrap, dest_dir, foreman.LANE_SANDBOX_BWRAP_NAME))


def main(argv, environ=os.environ):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("launcher", help="the static lane_sandbox_launcher")
    parser.add_argument("bwrap", help="the pinned bubblewrap")
    parser.add_argument(
        "--dest", default=os.path.join(
            environ.get("HOME", os.path.expanduser("~")),
            foreman.LANE_SANDBOX_INSTALL_DIR),
        help="where to install (default: $HOME/"
        f"{foreman.LANE_SANDBOX_INSTALL_DIR})")
    args = parser.parse_args(argv)
    # `bazel run` starts this in the runfiles tree, which the two programs'
    # paths are relative to, and names the directory it was started from in
    # BUILD_WORKING_DIRECTORY (bazel.build/docs/user-manual, "run"), which a
    # relative --dest is relative to.
    dest = os.path.join(environ.get("BUILD_WORKING_DIRECTORY", os.getcwd()),
                        args.dest)
    for path in install(os.path.abspath(args.launcher),
                        os.path.abspath(args.bwrap), os.path.abspath(dest)):
        print(f"installed {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
