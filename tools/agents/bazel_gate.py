#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Host-wide weighted admission for Bazel clients.

Run with python3 -I tools/agents/bazel_gate.py [bazel|bazelisk] ARGS.
Heavy and unrecognized commands reserve units; known cheap commands do not.
The gate is always on: no environment variable or argument turns it off (russ,
F214, "no escape hatch"). The pre-merge command (premerge.COMMAND) is also
supervised, so that its result can be recorded (tools/agents/README.md, "The
pre-merge record").
"""

import argparse
import contextlib
import ctypes
import fcntl
import itertools
import json
import os
import pathlib
import re
import shutil
import signal
import subprocess
import sys
import tempfile

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import premerge  # noqa: E402


HEAVY = frozenset(("build", "test", "run", "coverage"))
# The commands that run no action and start no compile or test worker, read
# from `bazel help COMMAND` of 9.2.0 (README, "bazel_gate"). mobile-install and
# print_action build as build does, so they and unknown commands stay full.
UNMETERED = frozenset((
    "query", "cquery", "aquery", "info", "shutdown", "version",
    "help", "license", "clean", "dump", "canonicalize-flags", "mod", "fetch",
    "vendor"))
# user.bazelrc: jobs=4, local_test_jobs=2, cpu=4;
# host=8 cores. A full invocation reserves 4 CPUs: 8/4 = 2 full slots.
# One unit is 2 CPUs (the host-test concurrency cap), so the budget is
# 8/2 = 4 units and a full slot costs 4/2 = 2. Light builds must also be
# capped to jobs=2 and cpu=2: merely charging them less while allowing four
# compiler jobs would admit 16 jobs on 8 cores. Caps are appended after user
# flags and only lower them (capped_args).
UNITS = 4
FULL = 2
CPUS_PER_UNIT = 2
TEST_JOBS = 2
# A single local, host-wide namespace, independent of cwd, lane, HOME and
# TMPDIR. Never unlink these files: flock locks inodes, not pathnames.
LOCK_DIRECTORY = pathlib.Path("/tmp/opencode/dcfs-bazel-slots")

# formal/README.md, "Trace validation of the gate": when this names a file,
# the gate appends one JSON line per step of formal/gate.tla.
TRACE_ENV = "DCFS_BAZEL_GATE_TRACE"
# A gate that traces names itself to the program of a run, and a gate the
# program starts puts the name on its begin line as `parent`: the model's
# Parents.
TRACE_PARENT_ENV = "DCFS_BAZEL_GATE_TRACE_PARENT"
_actors = itertools.count(1)

OPTION_VALUES = frozenset((
    "--config", "--test_arg", "--test_filter", "--test_tag_filters",
    "--test_size_filters", "--test_timeout", "--jobs", "-j",
    "--local_test_jobs", "--local_resources", "--define", "--copt",
    "--linkopt", "--platforms", "--test_env", "--action_env"))


def new_actor():
    """Names one gate invocation in a trace: the process id and a count."""
    return "%d.%d" % (os.getpid(), next(_actors))


def trace(actor, event, **fields):
    """Appends one line for `event` to the trace file, if there is one.

    One O_APPEND write per line, so lines of different processes do not mix.
    A line is written right after a lock is taken and right before one is
    let go, so that the order of the lines is the order of the locks.
    """
    path = os.environ.get(TRACE_ENV)
    if not path:
        return
    line = json.dumps(dict(s=actor, ev=event, **fields), separators=(",", ":"))
    fd = os.open(path, os.O_WRONLY | os.O_APPEND | os.O_CREAT | os.O_CLOEXEC,
                 0o644)
    try:
        os.write(fd, (line + "\n").encode("utf-8"))
    finally:
        os.close(fd)


def traced_flock(flock, actor, names):
    """Wraps flock to trace the calls of reserve; names maps fd to file."""

    def wrapper(fd, operation):
        name = names[fd]
        if operation == fcntl.LOCK_UN:
            trace(actor, "flock", op="un", f=name)
        try:
            flock(fd, operation)
        except BlockingIOError:
            trace(actor, "flock", op="nb", f=name, ok=False)
            raise
        except OSError:
            trace(actor, "flock_failed", f=name)
            raise
        if operation == fcntl.LOCK_EX:
            trace(actor, "flock", op="ex", f=name)
        elif operation == fcntl.LOCK_EX | fcntl.LOCK_NB:
            trace(actor, "flock", op="nb", f=name, ok=True)

    return wrapper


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
    merge_lane's own TestGraph.tests_reading over the same two genquery outputs
    (//tools:test_graph, //tools:test_list), so that this and the merge cannot
    disagree about what a change reaches. Bazel builds them and says where:
    `bazel info bazel-bin` is the directory that holds their output files
    (`bazel help info`: "each should be one of the keys (e.g. "bazel-bin")",
    and only its value is printed). A failure to know is a
    premerge.CoverageError, never an empty set.

    `bazel(args, capture)`: runs Bazel with the lane's startup options and
    returns (exit status, stdout).
    """
    # merge_lane is imported here: only a change with C++ needs the graph.
    import merge_lane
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
        graph = merge_lane.TestGraph.load(
            os.path.join(directory, "test_graph"),
            os.path.join(directory, "test_list"))
        packages = {}
        labels = [merge_lane.label_of(root, path, "HEAD", packages)
                  for path in changed]
    except merge_lane.Refusal as refusal:
        raise premerge.CoverageError(str(refusal))
    tier = set(graph.presubmit_tests())
    return [t for t in graph.tests_reading(labels) if t in tier]


def diff_coverage(run, executable, startup, units, spawn):
    """Runs the diff-coverage step of `run` (premerge.Run.cover) with Bazel's
    `startup` options and the caps of `units`, through `spawn(command,
    capture)`, which returns (exit status, output). Prints what it found and
    returns the status the command exits with: 0 for an answer that clears
    the merge (the step has no C++ to check, or the tool said ok), else 1."""
    def bazel(args, capture):
        argv = startup + args
        if units and args[0] in HEAVY:
            argv = capped_args(argv, units)
        # `test` prints its output on stderr; `info` is read from stdout, and
        # a startup warning on stderr is not a part of the path.
        return spawn([executable] + argv, capture and (
            "all" if args[0] == "test" else "stdout"))

    part, message = run.cover(
        bazel, lambda changed: affected_tests(bazel, run.root, changed))
    print("bazel_gate: diff coverage: " + message, file=sys.stderr)
    return 0 if part["verdict"] in ("none", "ok") else 1


def child_env(actor):
    """The environment of a run's program."""
    if not os.environ.get(TRACE_ENV):
        return None
    return dict(os.environ, **{TRACE_PARENT_ENV: actor})


def startup_end(argv):
    """Returns the command boundary, or None for ambiguous startup syntax."""
    i = 0
    while i < len(argv) and argv[i].startswith("-"):
        # Bazel's client parses startup options before the command:
        # https://bazel.build/reference/command-line-reference#startup-options
        # Require self-contained --name=value rather than copying its arity
        # table. Only batch's documented boolean spellings are needed here
        # to preserve the startup boundary (client_args below).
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


def weight(argv, guest_check=None):
    """Classifies conservatively from argv, without loading a Bazel graph."""
    command, args = command_parts(argv)
    if command in UNMETERED:
        return 0
    # Unknown or malformed command lines must not turn an unparsed startup
    # option's value into a free invocation. Only known cheap commands pass.
    if command not in HEAVY:
        return FULL
    if command == "build":
        return 1
    targets = []
    fast = False
    i = 0
    while i < len(args):
        arg = args[i]
        if arg.split("=", 1)[0] == "--target_pattern_file":
            return FULL
        if arg == "--config=fast" or (
                arg == "--config" and args[i + 1:i + 2] == ["fast"]):
            fast = True
        if arg in OPTION_VALUES:
            i += 2
            continue
        if not arg.startswith("-"):
            targets.append(arg)
        i += 1
    if any("/../" in target for target in targets):
        return FULL
    # Agent tooling is host-only (tools/agents/BUILD.bazel). Other tools
    # include QEMU tests even under --config=fast. Unknown patterns, suites
    # outside tools, dcfs guest tests, test/qemu and formal TLC cost full.
    # Do not infer lightness from --config=fast: it also selects guest tests.
    tools = targets and all(
        t.startswith(("//tools:", "//tools/"))
        for t in targets)
    if not tools:
        return FULL
    # The F180 row in docs/plan/followups.tsv prices this exact fast tools
    # selection at one unit, despite its small QEMU tests. Keep
    # the exception narrow: adding an explicit guest target still costs full.
    if fast and targets == ["//tools/..."]:
        return 1
    if all(t.startswith(("//tools/agents:", "//tools/agents/"))
           for t in targets):
        return 1
    return 1 if guest_check is not None and not guest_check(targets) else FULL


def tools_have_guests(executable, startup, targets, run=subprocess.run):
    """One package-scoped, unconfigured query; no deps traversal or analysis.

    tests() expands suites; srcs identifies QEMU's launcher even for an alias
    or a suite in tools. A failed query is conservatively full weight.
    Query language: https://bazel.build/query/language#attr
    """
    patterns = " ".join('"%s"' % t.replace("\\", "\\\\").replace('"', '\\"')
                        for t in targets)
    expression = ('let selected = tests(set(%s)) in '
                  'attr(srcs, "run-qemu[.]sh", $selected) + '
                  'filter("^//formal[:/]", $selected)') % patterns
    done = run([executable] + startup + [
        "query", "--output=label", "--noshow_progress", expression],
               capture_output=True, text=True, check=False)
    return done.returncode != 0 or bool(done.stdout.strip())


INTEGER = re.compile(r"[0-9]+")
NUMBER = re.compile(r"[0-9]+(?:\.[0-9]*)?|\.[0-9]+")
JOBS_FLAGS = {"--jobs": "jobs", "-j": "jobs",
              "--local_test_jobs": "test_jobs"}


def caller_values(args):
    """The value of the last occurrence of each flag the gate caps in `args`
    (the arguments before a `--`), as the caller spelled it: a dict keyed
    "jobs", "test_jobs" and "cpu". `--name=value` and `--name value` (and
    `-j`) are both read, as Bazel reads them; `--local_resources` gives
    "cpu" only for a `cpu=` assignment, and the other resources it names
    are not capped. The value of an option that takes one, such as
    `--test_arg`, is not a flag (OPTION_VALUES, as weight reads it)."""
    values = {}
    i = 0
    while i < len(args):
        name, equals, value = args[i].partition("=")
        if name in OPTION_VALUES and not equals:
            i += 1
            value = args[i] if i < len(args) else ""
        if name in JOBS_FLAGS:
            values[JOBS_FLAGS[name]] = value
        elif name == "--local_resources" and value.startswith("cpu="):
            values["cpu"] = value[len("cpu="):]
        i += 1
    return values


def lowered(given, cap, pattern):
    """The value to leave a flag at: the caller's own `given` when it is a
    positive number below `cap`, else `cap`. A cap only lowers, because
    Bazel takes the last occurrence of a flag ("When specified multiple
    times, the last instance wins", "Options" of
    https://bazel.build/docs/user-manual) and the cap comes last.

    Bazel also reads "auto", HOST_CPUS and HOST_RAM, optionally followed by
    [-|*]<float>, for --jobs, --local_test_jobs and --local_resources, per
    https://bazel.build/reference/command-line-reference
    What they come to is not known here, so an expression, like any value
    that is not a plain number, gets the cap. Zero gets it too:
    --local_test_jobs=0 leaves the number of test jobs to the local
    resources, so it limits nothing (the same entry); --jobs takes 1 to
    5000 there, so 0 is no value to keep; for --local_resources=cpu=0 the
    docs say nothing, and the cap is a conservative choice.
    """
    if given is not None and pattern.fullmatch(given):
        if 0 < float(given) < cap:
            return given
    return str(cap)


def capped_args(argv, units):
    """`argv` with the gate's caps appended before a `--`: the lowest of the
    cap and the value the caller gave, each flag by its last occurrence."""
    cpus = units * CPUS_PER_UNIT
    boundary = argv.index("--") if "--" in argv else len(argv)
    given = caller_values(argv[startup_end(argv) or 0:boundary])
    caps = ["--jobs=" + lowered(given.get("jobs"), cpus, INTEGER),
            "--local_resources=cpu=" + lowered(given.get("cpu"), cpus, NUMBER),
            "--local_test_jobs=" + lowered(given.get("test_jobs"), TEST_JOBS,
                                           INTEGER)]
    return argv[:boundary] + caps + argv[boundary:]


def runs_program(argv):
    """Whether argv is a `bazel run` whose program the gate runs itself.

    A run that names its own --script_path runs nothing, so it is a build.
    """
    command, args = command_parts(argv)
    return command == "run" and not any(
        arg.split("=", 1)[0] == "--script_path" for arg in args)


def client_args(argv, units, script=None):
    """The client's arguments: resource caps, and for a run the script path."""
    if not units:
        return argv
    boundary = startup_end(argv)
    if boundary is None:
        # Guessing here could put resource caps in a startup option's value.
        raise ValueError(
            "ambiguous startup options: use --name=value; "
            "bare options other than --batch/--nobatch are not supported")
    argv = capped_args(argv, units)
    if script is not None:
        end = argv.index("--") if "--" in argv else len(argv)
        argv = argv[:end] + ["--script_path=%s" % script] + argv[end:]
    return argv


# <sys/inotify.h>: IN_CLOSE_WRITE, "Writable file was closed" (inotify(7)); the
# gate opens every slots file for appending, so the close of one is that event.
IN_CLOSE_WRITE = 0x00000008
# inotify_init1(2): "IN_CLOEXEC: set the close-on-exec flag", the value of
# O_CLOEXEC; the descriptor is therefore out of every child.
IN_CLOEXEC = os.O_CLOEXEC
# inotify(7): a read buffer of sizeof(struct inotify_event) + NAME_MAX + 1 bytes
# "will be sufficient to read at least one event"; its example reads 4096.
EVENT_BUFFER = 4096


def release_watch(directory):
    """An inotify descriptor on the slots directory, readable once a file in
    it that was open for writing is closed.

    A claim holds its unit files open until it ends, and the kernel closes
    them when a process dies, SIGKILL included, so the close of a unit file is
    the release of the unit, for any of the units at once. flock can wait for
    one lock only. inotify has no Python binding in the standard library;
    ctypes calls inotify_init1(2) and inotify_add_watch(2) of the C library
    (https://docs.python.org/3/library/ctypes.html#ctypes.CDLL).
    """
    libc = ctypes.CDLL(None, use_errno=True)
    fd = libc.inotify_init1(IN_CLOEXEC)
    if fd < 0:
        number = ctypes.get_errno()
        raise OSError(number, os.strerror(number), "inotify_init1")
    if libc.inotify_add_watch(fd, os.fsencode(directory), IN_CLOSE_WRITE) < 0:
        number = ctypes.get_errno()
        os.close(fd)
        raise OSError(number, os.strerror(number), str(directory))
    return fd


def wait_for_release(watch):
    """Blocks until the watch reports a close. Reading removes the events it
    returns, so that the next wait is for one that comes after."""
    os.read(watch, EVENT_BUFFER)


@contextlib.contextmanager
def reserve(directory, units, flock=fcntl.flock, actor=None, wait=None):
    """Claims atomically under admission and holds admission while it waits.

    A claim that does not fit lets go of the units it took, keeps admission
    and blocks until a unit it found occupied is released (`wait`, a call
    with the watch, which tests replace to see the block). Each wake drives one
    bounded scan, not a timed poll or failed-work retry. The claims are served
    in the order of admission, so a full-budget one is not overtaken by the
    lighter ones that come after it (flock does not order the callers that
    wait for admission among themselves: flock(2)). See README, "bazel_gate",
    for what the head-of-line blocking costs.
    """
    if not 0 <= units <= UNITS:
        raise ValueError("invalid Bazel slot weight: %s" % units)
    actor = actor or new_actor()
    parent = os.environ.get(TRACE_PARENT_ENV)
    trace(actor, "begin", w=units, **({"parent": parent} if parent else {}))
    with _claim(directory, units, flock, actor,
                wait or wait_for_release) as held:
        try:
            yield held
        finally:
            # Before the descriptors close: the order of the lines is the
            # order of the locks.
            trace(actor, "released")


@contextlib.contextmanager
def _claim(directory, units, flock, actor, wait):
    """The claim of reserve, held until its caller leaves the with block."""
    if units == 0:
        yield []
        return
    directory.mkdir(parents=True, exist_ok=True)
    # flock(2): locks belong to open file descriptions, survive exec, and
    # disappear on last close, including SIGKILL. Python fcntl.flock accepts
    # an fd, raises OSError on failure and blocks without LOCK_NB.
    # https://man7.org/linux/man-pages/man2/flock.2.html
    # https://docs.python.org/3/library/fcntl.html#fcntl.flock
    with contextlib.ExitStack() as stack:
        locks = [stack.enter_context(open(
            directory / ("unit-%d" % index), "a", encoding="utf-8"))
                 for index in range(UNITS)]
        with open(directory / "admission", "a", encoding="utf-8") as admission:
            if os.environ.get(TRACE_ENV):
                flock = traced_flock(flock, actor, {
                    lock.fileno(): pathlib.Path(lock.name).name
                    for lock in locks + [admission]})

            def scan():
                held = []
                for lock in locks:
                    try:
                        flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
                    except BlockingIOError:
                        pass
                    else:
                        held.append(lock.fileno())
                        if len(held) == units:
                            break
                return held

            def claim():
                flock(admission.fileno(), fcntl.LOCK_EX)
                watch = None
                try:
                    held = scan()
                    while len(held) != units:
                        # No partial claim crosses the wait. Only a failed
                        # scan unlocks here, because its files stay open
                        # across the wait. An exception, such as a signal's
                        # AdmissionCancelled, skips it: closing the
                        # descriptors in the ExitStack below is what releases
                        # the claims, and admission, then (flock(2) above).
                        for fd in held:
                            flock(fd, fcntl.LOCK_UN)
                        trace(actor, "wait")
                        if watch is None:
                            # A release before the watch exists sends no
                            # event, so the first wait is the scan that
                            # follows the making of the watch.
                            watch = release_watch(directory)
                        else:
                            wait(watch)
                        trace(actor, "wake")
                        held = scan()
                finally:
                    if watch is not None:
                        os.close(watch)
                flock(admission.fileno(), fcntl.LOCK_UN)
                return held

            held = claim()
        yield held


def main(argv, directory=LOCK_DIRECTORY):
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
    actor = new_actor()

    class AdmissionCancelled(Exception):
        """Unwinds a blocking admission wait before any client exists."""

    # The gate stays to write the record once Bazel has exited.
    recorded = premerge.is_premerge_command(bazel_args)
    bep_directory = tempfile.mkdtemp(prefix="dcfs-bep-") if recorded else None
    try:
        boundary = startup_end(bazel_args)
        if boundary is None:
            units = FULL
        else:
            startup = bazel_args[:boundary]
            units = weight(
                bazel_args, guest_check=lambda targets: tools_have_guests(
                    executable, startup, targets))
        child = None
        launching = False
        pending = []
        # Whether another client may start under this claim: a pre-merge run
        # whose client has not failed runs the coverage step's, one after the
        # other. A signal while none runs would be lost on the exited `child`
        # (formal/gate.tla, NoSignalDroppedBeforeNextClient), so it cancels.
        more = recorded

        def forward(signum, frame):
            if child is not None:
                child.send_signal(signum)
                if child.returncode is None:
                    trace(actor, "signal", where="forwarded")
                    return
                # send_signal does nothing once the client has exited: after
                # the last client's child.wait() returned, until the handlers
                # are restored, the signal is lost (README).
                if not more:
                    trace(actor, "signal", where="swallowed")
                    return
                trace(actor, "signal", where="cancel")
                raise AdmissionCancelled(signum)
            elif launching:
                pending.append(signum)
                trace(actor, "signal", where="queued")
            else:
                trace(actor, "signal", where="cancel")
                # Raising interrupts flock instead of Python restarting it;
                # reserve's context managers close any partial reservation.
                raise AdmissionCancelled(signum)

        def spawn(command, capture):
            """Runs one Bazel command of the coverage step as the client
            was, so that a signal reaches it; returns (status, output).
            `capture`: False, "stdout" (stderr passes through) or "all"."""
            nonlocal child
            # This runs each client of the coverage step. A signal while one
            # starts waits in `pending`, as for the presubmit client, and
            # `child` is reset so that it never names the client that has
            # already exited.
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

        # Install before admission: cancellation must also interrupt flock.
        # Unknown native handlers are reported as None, not restorable values.
        # https://docs.python.org/3/library/signal.html#signal.signal
        with contextlib.ExitStack() as handlers:
            for signum in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP,
                           signal.SIGQUIT):
                previous = signal.signal(signum, forward)
                handlers.callback(signal.signal, signum,
                                  previous if previous is not None
                                  else signal.SIG_DFL)
            trace(actor, "install")
            script = None
            if runs_program(bazel_args):
                # The client builds under the claim and writes a script; the
                # gate lets go of the claim, then runs it. `bazel help run`:
                # "If your script needs stdin or execution not constrained by
                # the bazel lock, use 'bazel run --script_path' to write a
                # script and then execute it." A program held under the claim
                # deadlocks when it runs Bazel through the gate again
                # (formal/gate.tla, BugHoldThroughProgram; README, bazel_gate).
                script = pathlib.Path(handlers.enter_context(
                    tempfile.TemporaryDirectory(prefix="bazel_gate_"))
                                      ) / "run.sh"
            with reserve(directory, units, actor=actor):
                # Python open's CLOEXEC default and Popen's close_fds keep
                # server lifetimes out of flock ownership (flock(2), README).
                # Unlike exec plus forced batch, this permits run tools'
                # nested queries.
                # Accept SIGKILL releasing a live client's claim rather than
                # PDEATHSIG machinery that cannot cover descendants (README).
                # https://docs.python.org/3/library/subprocess.html#subprocess.Popen
                launching = True
                trace(actor, "launching")
                run = None
                bep_path = None
                if recorded:
                    # The tree is read right before Bazel starts, after any
                    # wait for admission.
                    run = premerge.Run(os.getcwd(),
                                       premerge.dashboard_dir(os.environ))
                    bep_path = os.path.join(bep_directory, "bep.json")
                try:
                    client = list(client_args(bazel_args, units, script))
                    if recorded:
                        # The command has no `--`: a flag appended at the end
                        # is a flag of Bazel's.
                        client.append("%s=%s" % (premerge.BUILD_EVENT_FLAG,
                                                 bep_path))
                    process = subprocess.Popen(
                        [executable] + client, close_fds=True)
                except (OSError, ValueError):
                    trace(actor, "launch_failed")
                    raise
                with process as child:
                    trace(actor, "spawned")
                    for signum in pending:
                        child.send_signal(signum)
                    pending.clear()
                    status = child.wait()
                    more = more and status == 0
                    trace(actor, "reaped", status=status)
                if run is not None:
                    # Popen returns -N for a client killed by signal N; as
                    # below. Inside the claim: the coverage step that follows
                    # runs Bazel as heavily as the run did.
                    status = status if status >= 0 else 128 - status
                    print("bazel_gate: " + run.finish(status, bep_path),
                          file=sys.stderr)
                    more = more and run.recorded
                    if more:
                        status = diff_coverage(
                            run, executable, bazel_args[:boundary], units,
                            spawn)
                        more = False
                # A signal from here until the program is bound waits in
                # `pending`, as while the client starts.
                program = script is not None and status == 0
                if program:
                    child = None
                    launching = True
            # The claim is let go (the `released` line); a run's program runs
            # without one. A failed build runs no program.
            if program:
                with subprocess.Popen(
                        [str(script)], close_fds=True,
                        env=child_env(actor)) as child:
                    for signum in pending:
                        child.send_signal(signum)
                    status = child.wait()
                    trace(actor, "program_exited", status=status)
    except AdmissionCancelled as error:
        # Bash Exit Status: a signal N maps to 128+N. No client ran, so there
        # is no Popen status to convert.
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
    status = status if status >= 0 else 128 - status
    trace(actor, "exit", status=status)
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
