#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Supervises a Bazel client: the disk check, signal forwarding, the record.

Run with python3 -I tools/agents/bazel_gate.py [bazel|bazelisk] ARGS.
A command that may run an action is refused while the output base's disk is
short of space (space_refusal); a refused or accepted command starts its
client at once: nothing queues, nothing is counted. The wrapper forwards
SIGINT, SIGTERM, SIGHUP and SIGQUIT to the client and returns its status;
a `bazel run`'s program it runs itself, and a signal before the program may
start cancels the program (exit 128+N).
The disk check is always on: no environment variable or argument turns it
off (russ, F214, "no escape hatch"). The pre-merge command
(premerge.COMMAND) is also supervised, so that its result can be recorded
(tools/agents/README.md, "The pre-merge record").
"""

import argparse
import contextlib
import os
import pathlib
import shutil
import signal
import subprocess
import sys
import tempfile

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import premerge  # noqa: E402
import test_graph  # noqa: E402


# The commands that run no action and start no compile or test worker, read
# from `bazel help COMMAND` of 9.2.0 (README, "bazel_gate"). mobile-install and
# print_action build as build does, so they and unknown commands are checked
# for disk space.
NO_ACTION = frozenset((
    "query", "cquery", "aquery", "info", "shutdown", "version",
    "help", "license", "clean", "dump", "canonicalize-flags", "mod", "fetch",
    "vendor"))

# F1109 (russ, 2026-11-18): ~/.cache/bazel filled and every run failed with
# ENOSPC. Measured that day: a lane's output base costs 9.1 GiB once built
# (external/ 2.8, of which the LLVM toolchain 2.1; execroot bazel-out 6.3),
# and the repository cache (13 GiB) was already shared by every base. A heavy
# command is refused while the filesystem of the output root has less than
# 1.5 cold lanes free, or fewer than 5% of its inodes.
# statvfs(3): f_bavail is in f_frsize units, f_favail counts inodes.
# https://man7.org/linux/man-pages/man3/statvfs.3.html
OUTPUT_ROOT = pathlib.Path("~/.cache/bazel").expanduser()
MIN_FREE_BYTES = 14 * 2**30
MIN_FREE_INODE_PERCENT = 5


def backing_file(path, sys_root="/sys"):
    """The file behind the loop device that holds `path`, or None (a plain
    disk). sysfs-block-loop: /sys/block/loopN/loop/backing_file, and
    /sys/dev/block/MAJ:MIN names the device of a st_dev.
    https://www.kernel.org/doc/Documentation/ABI/testing/sysfs-block-loop"""
    dev = os.stat(path).st_dev
    name = os.path.basename(os.path.realpath(os.path.join(
        sys_root, "dev", "block", "%d:%d" % (os.major(dev), os.minor(dev)))))
    try:
        with open(os.path.join(sys_root, "block", name, "loop",
                               "backing_file"), encoding="utf-8") as file:
            return file.read().strip() or None
    except OSError:
        return None  # not a loop device


def _short(path, what):
    """Why the filesystem holding `path` is short, or None."""
    stat = os.statvfs(path)
    free = stat.f_bavail * stat.f_frsize
    if free < MIN_FREE_BYTES:
        return ("free space on the filesystem of %s%s is %.1f GiB, below "
                "the %.1f GiB bound (one cold lane costs 9.1 GiB, F1109)"
                % (path, what, free / 2**30, MIN_FREE_BYTES / 2**30))
    if stat.f_files and (stat.f_favail * 100 <
                         stat.f_files * MIN_FREE_INODE_PERCENT):
        return ("free inodes on the filesystem of %s%s are %.1f%%, below "
                "the %d%% bound (F1109)"
                % (path, what, stat.f_favail * 100 / stat.f_files,
                   MIN_FREE_INODE_PERCENT))
    return None


# What a refused run is told to do: the room is not its to make.
SPACE_FIX = ("; fix: delete nothing yourself: stop, and tell Main, who may "
             "clean the output base of a checkout that will never be used "
             "again (a live lane's goes to russ); see "
             "docs/rules/process/bazel-output-bases.md")


def space_refusal(path):
    """Why a heavy command must not start now, with what to do about it, or
    None: the filesystem holding `path`, or the one holding the loop image
    behind it (a sparse file: its room is that filesystem's), is short of
    space or inodes."""
    try:
        refusal = _short(path, "")
        image = backing_file(path)
        if refusal is None and image is not None:
            refusal = _short(os.path.dirname(image),
                             " (backing the loop image %s)" % image)
    except OSError:
        return None  # no output root yet: a first run creates it
    return refusal + SPACE_FIX if refusal else None


# How much of a candidate's start is read to see whether it is a script: a
# wrapper is a few lines, and a real bazel (bazelisk is an executable of
# several MB) is not read to its end. 64 KiB is far over any shim.
SHIM_BYTES = 65536


def looping_wrapper(path):
    """Why the file `path` is a wrapper of this gate (the exec would start
    the gate again), or None: it is a script whose text names bazel_gate.

    That is the shape a PATH shim has when it exists to send `bazel` through
    the gate, and the gate's own file has it too, so a link or a copy of the
    gate is one (no inode comparison: nothing could tell it from this).
    Such a shim named `bazel` made `os.execvp("bazel")` find it again, and
    two processes exec'd each other with no Bazel started
    (docs/plan/notes/F277c-diff-coverage-cost-2026-10-30.md, "Mistake of
    mine").
    """
    try:
        with open(path, "rb") as f:
            head = f.read(SHIM_BYTES)
    except OSError:
        return None
    if head.startswith(b"#!") and b"bazel_gate" in head:
        return "it is a script that runs bazel_gate"
    return None


def exec_loop(executable, environ):
    """A refusal text when exec of `executable` (found by PATH as exec finds
    it, shutil.which) would run a wrapper of this gate, else None."""
    found = shutil.which(executable, path=environ.get("PATH"))
    why = looping_wrapper(found) if found else None
    if why is None:
        return None
    return ("refusing to run %s: %s, so the gate would run itself without "
            "ever starting Bazel. Put the real bazel first on PATH, or name "
            "it by path (for example /usr/bin/bazel)." % (found, why))


def affected_tests(bazel, root, changed):
    """The tests of the presubmit tier that read the changed files:
    test_graph.TestGraph.tests_reading over the same two genquery outputs
    (//tools:test_graph, //tools:test_list), so that this and the merge cannot
    disagree about what a change reaches. Bazel builds them and says where:
    `bazel info bazel-bin` is the directory that holds their output files
    (`bazel help info`: "each should be one of the keys (e.g. "bazel-bin")",
    and only its value is printed). A failure to know is a
    premerge.CoverageError, never an empty set.

    `bazel(args, capture)`: runs Bazel with the lane's startup options and
    returns (exit status, stdout).
    """
    status, _ = bazel(["build", "//tools:test_graph", "//tools:test_list"],
                      False)
    if status != 0:
        raise premerge.CoverageError(
            "bazel build of the test graph exited with status %d" % status)
    status, out = bazel(["info", "bazel-bin"], True)
    if status != 0 or not out.strip():
        raise premerge.CoverageError(
            "bazel info bazel-bin exited with status %d" % status)
    directory = os.path.join(out.strip(), "tools")
    try:
        graph = test_graph.TestGraph.load(
            os.path.join(directory, "test_graph"),
            os.path.join(directory, "test_list"))
        packages = {}
        labels = [test_graph.label_of(root, path, "HEAD", packages)
                  for path in changed]
    except test_graph.Refusal as refusal:
        raise premerge.CoverageError(str(refusal))
    tier = set(graph.presubmit_tests())
    return [t for t in graph.tests_reading(labels) if t in tier]


def diff_coverage(run, executable, startup, spawn):
    """Runs the diff-coverage step of `run` (premerge.Run.cover) with Bazel's
    `startup` options, through `spawn(command, capture)`, which returns (exit
    status, output). Prints what it found and returns the status the command
    exits with: 0 for an answer that clears the merge (the step has no C++ to
    check, or the tool said ok), else 1."""
    def bazel(args, capture):
        # `test` prints its output on stderr; `info` is read from stdout, and
        # a startup warning on stderr is not a part of the path.
        return spawn([executable] + startup + args, capture and (
            "all" if args[0] == "test" else "stdout"))

    part, message = run.cover(
        bazel, lambda changed: affected_tests(bazel, run.root, changed))
    print("bazel_gate: diff coverage: " + message, file=sys.stderr)
    return 0 if part["verdict"] in ("none", "ok") else 1


def startup_end(argv):
    """Returns the command boundary, or None for ambiguous startup syntax."""
    i = 0
    while i < len(argv) and argv[i].startswith("-"):
        # Bazel's client parses startup options before the command:
        # https://bazel.build/reference/command-line-reference#startup-options
        # Require self-contained --name=value rather than copying its arity
        # table. Only batch's documented boolean spellings are needed here
        # to preserve the startup boundary.
        if not (argv[i].startswith("--") and "=" in argv[i]) and (
                argv[i] not in ("--batch", "--nobatch")):
            return None
        i += 1
    return i


def command_parts(argv):
    """Returns the subcommand and its args, excluding run's program args."""
    i = startup_end(argv)
    if i is None or i >= len(argv):
        return None, []
    args = argv[i + 1:]
    if argv[i] == "run" and "--" in args:
        args = args[:args.index("--")]
    return argv[i], args


def runs_program(argv):
    """Whether argv is a `bazel run` whose program the wrapper runs itself.

    A run that names its own --script_path runs nothing, so it is a build.
    """
    command, args = command_parts(argv)
    return command == "run" and not any(
        arg.split("=", 1)[0] == "--script_path" for arg in args)


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("args", nargs=argparse.REMAINDER,
                        help="[bazel|bazelisk] startup-options command args")
    # REMAINDER permits Bazel startup options after an explicit executable.
    # With an implicit executable, prepend it before argparse sees flags.
    # The gate's own --help must not reach `bazel --help`: bazelisk downloads
    # Bazel for it where none is installed (direct_invocation_test covers
    # this).
    if argv and os.path.basename(argv[0]) not in (
            "bazel", "bazelisk", "-h", "--help"):
        argv = ["bazel"] + argv
    args = parser.parse_args(argv).args
    if not args:
        parser.error("a Bazel command is required")
    executable, bazel_args = args[0], args[1:]
    loop = exec_loop(executable, os.environ)
    if loop is not None:
        print("bazel_gate: " + loop, file=sys.stderr)
        return 1

    # The check comes first: a command that may run an action (any command
    # not in NO_ACTION, an unparsable one included) starts nothing before it
    # is known to have room.
    command, _ = command_parts(bazel_args)
    if command not in NO_ACTION:
        refusal = space_refusal(OUTPUT_ROOT)
        if refusal:
            print("bazel_gate: refusing to start: " + refusal,
                  file=sys.stderr)
            return 1

    class Cancelled(Exception):
        """Unwinds the pre-merge run when a signal comes between clients."""

    # The gate stays to write the record once Bazel has exited.
    recorded = premerge.is_premerge_command(bazel_args)
    bep_directory = tempfile.mkdtemp(prefix="dcfs-bep-") if recorded else None
    try:
        child = None
        # A signal that comes while no client exists yet waits here, and is
        # sent to the client once it is bound.
        pending = []
        # Whether another client may start: a pre-merge run whose client has
        # not failed runs the coverage step's, one after the other. A signal
        # between two of them would be lost on the exited `child`, so it
        # cancels the run instead.
        more = recorded
        # A `bazel run` whose program the wrapper runs is `building` until
        # the program may start; a signal then is kept in `cancels`, and no
        # program follows it (README, bazel_gate). Handlers run in the main
        # thread between bytecodes, and main resets `child`, clears
        # `building`, then reads `cancels`: each signal is read there or
        # waits in `pending` for the program. Tests: bazel_gate_test.py:
        # test_a_signal_after_a_runs_*, test_a_signal_the_build_client_*,
        # test_signal_while_the_program_starts_is_queued_for_it.
        building = runs_program(bazel_args)
        cancels = []

        def forward(signum, frame):
            if building:
                cancels.append(signum)
            if child is None:
                pending.append(signum)
                return
            child.send_signal(signum)
            if child.returncode is None:
                return
            # send_signal does nothing once the client has exited: after
            # the last client's child.wait() returned, until the handlers
            # are restored, the signal is lost (README).
            if more:
                raise Cancelled(signum)

        def spawn(command, capture):
            """Runs one Bazel command of the coverage step as the client
            was, so that a signal reaches it; returns (status, output).
            `capture`: False, "stdout" (stderr passes through) or "all"."""
            nonlocal child
            # A signal while one starts waits in `pending`, as for the
            # presubmit client, and `child` is reset so that it never names
            # the client that has already exited.
            child = None
            process = subprocess.Popen(
                command, close_fds=True,
                stdout=subprocess.PIPE if capture else None,
                stderr=subprocess.STDOUT if capture == "all" else None,
                text=True)
            child = process
            for signum in pending:
                child.send_signal(signum)
            pending.clear()
            output, _ = process.communicate()
            code = process.returncode
            return code if code >= 0 else 128 - code, output or ""

        # https://docs.python.org/3/library/signal.html#signal.signal
        # Unknown native handlers are reported as None, not restorable values.
        with contextlib.ExitStack() as handlers:
            for signum in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP,
                           signal.SIGQUIT):
                previous = signal.signal(signum, forward)
                handlers.callback(signal.signal, signum,
                                  previous if previous is not None
                                  else signal.SIG_DFL)
            run = None
            bep_path = None
            if recorded:
                run = premerge.Run(os.getcwd(),
                                   premerge.dashboard_dir(os.environ))
                bep_path = os.path.join(bep_directory, "bep.json")
            client = list(bazel_args)
            script = None
            if building:
                # The client builds and writes a script, and the wrapper runs
                # it as its own child (`bazel help run`: "If your script needs
                # stdin or execution not constrained by the bazel lock, use
                # 'bazel run --script_path' to write a script and then
                # execute it."). Bazel 9's client, run plain, goes on to exec
                # the program with no check for a signal after its build, and
                # its handler only cancels the server: a SIGINT or SIGTERM in
                # that window is swallowed and the program runs on (the CI
                # cancel of ci_test_driver). Here such a signal cancels the
                # program (`building`).
                script = os.path.join(handlers.enter_context(
                    tempfile.TemporaryDirectory(prefix="bazel_gate_")),
                                      "run.sh")
                end = client.index("--") if "--" in client else len(client)
                client[end:end] = ["--script_path=%s" % script]
            if recorded:
                # The command has no `--`: a flag appended at the end is a
                # flag of Bazel's.
                client.append("%s=%s" % (premerge.BUILD_EVENT_FLAG, bep_path))
            # Popen's close_fds keeps descriptors of the gate out of a Bazel
            # server that outlives the client.
            # https://docs.python.org/3/library/subprocess.html#subprocess.Popen
            with subprocess.Popen([executable] + client,
                                  close_fds=True) as process:
                child = process
                for signum in pending:
                    child.send_signal(signum)
                pending.clear()
                status = child.wait()
                more = more and status == 0
            if run is not None:
                # Popen returns -N for a client killed by signal N; as
                # below.
                status = status if status >= 0 else 128 - status
                print("bazel_gate: " + run.finish(status, bep_path),
                      file=sys.stderr)
                more = more and run.recorded
                if more:
                    status = diff_coverage(
                        run, executable, bazel_args[:startup_end(bazel_args)],
                        spawn)
                    more = False
            if script is not None and status != 0:
                # A failed build runs no program, so `building` stays set and
                # every signal up to here is in `cancels`.
                if cancels:
                    return 128 + cancels[0]
            elif script is not None:
                # The order is the one `building` states: from the clear on,
                # a signal waits in `pending` for the program.
                child = None
                building = False
                if cancels:
                    # Bash Exit Status: a signal N maps to 128+N, as below.
                    return 128 + cancels[0]
                with subprocess.Popen([script], close_fds=True) as process:
                    child = process
                    for signum in pending:
                        child.send_signal(signum)
                    pending.clear()
                    status = child.wait()
    except Cancelled as error:
        # Bash Exit Status: a signal N maps to 128+N.
        # https://www.gnu.org/software/bash/manual/html_node/Exit-Status.html
        return 128 + error.args[0]
    except (OSError, ValueError) as error:
        print("bazel_gate: %s: %s" % (executable, error), file=sys.stderr)
        return 1
    finally:
        if bep_directory is not None:
            shutil.rmtree(bep_directory, ignore_errors=True)
    # Popen returns -N for a client killed by signal N; Bash maps it to 128+N
    # as above.
    return status if status >= 0 else 128 - status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
