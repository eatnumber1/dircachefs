#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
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
import threading

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gate_queue  # noqa: E402
import premerge  # noqa: E402
import test_graph  # noqa: E402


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

# A `--config=remote` build, test or coverage whose selection holds nothing
# tagged to execute here (LOCAL_TAGS) reserves 0 units: its only local load
# is the Bazel client, and it keeps cpu=2 as a backstop. One that does, or
# whose query fails, reserves REMOTE = a full slot, as a local test run:
# cpu=4 and two test jobs, so two guests of two vCPUs run at once (at one
# unit they ran one at a time; russ, 2026-12-11). UNITS / REMOTE = 2 of them
# use at most 2 * 4 = 8 CPUs. Neither gets a --jobs cap, which bounds remote
# actions too. A `run` is neither: its program runs outside Bazel's
# resource manager. README, "Remote invocations".
UNITS = 4
FULL = 2
REMOTE = FULL
CPUS_PER_UNIT = 2
TEST_JOBS = 2
# A single local, host-wide namespace, independent of cwd, lane, HOME and
# TMPDIR. Never unlink these files: flock locks inodes, not pathnames.
LOCK_DIRECTORY = pathlib.Path("/tmp/opencode/dcfs-bazel-slots")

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
    "--linkopt", "--platforms", "--test_env", "--action_env",
    "--script_path"))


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
    """Wraps flock to trace the calls of reserve; names maps fd to file (read
    at each call: the waits of a claim add their own descriptors)."""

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


def diff_coverage(run, executable, startup, units, spawn):
    """Runs the diff-coverage step of `run` (premerge.Run.cover) with Bazel's
    `startup` options and the caps of `units`, through `spawn(command,
    capture)`, which returns (exit status, output). Prints what it found and
    returns the status the command exits with: 0 for an answer that clears
    the merge (the step has no C++ to check, or the tool said ok), else 1."""
    def bazel(args, capture):
        argv = startup + args
        if args[0] in HEAVY and (units or remote_caps(argv)):
            argv = capped_args(argv, units)
        # `test` prints its output on stderr; `info` is read from stdout, and
        # a startup warning on stderr is not a part of the path.
        return spawn([executable] + argv, capture and (
            "all" if args[0] == "test" else "stdout"))

    part, message = run.cover(
        bazel, lambda changed: affected_tests(bazel, run.root, changed))
    print("bazel_gate: diff coverage: " + message, file=sys.stderr)
    return 0 if part["verdict"] in ("none", "ok") else 1


# The marker of a held claim: while a gate holds units, its clients have
# DCFS_GATE_CLAIM=<the gate's pid>:<its start time> in their environment. A
# gate started with it set, naming a live process of that start time, would
# wait behind the claim at the head of the line, which waits for units its own
# parent holds, and neither would end (formal/gate.tla, RefuseUnderClaim): it
# refuses at once. It sees only a marker that reaches it: a client that clears
# its environment, or a pid namespace of its own, hides the holder, and the
# gate goes on (README, "A gate under a held claim").
CLAIM_ENV = "DCFS_GATE_CLAIM"
MARKER = re.compile(r"([0-9]+):([0-9]+)")


def process_start_time(pid):
    """The start time of process `pid`, in clock ticks since boot, as a
    string of digits: field 22 of /proc/PID/stat (the kernel's
    Documentation/filesystems/proc.rst, Table 1-4: `start_time`, the 22nd of
    the fields it lists, "time the process started after system boot"), or
    None when there is no such process or the file cannot be read.

    The second field of the line is the name of the program in parentheses,
    and a program may set it to any bytes (prctl(2), PR_SET_NAME), spaces and
    parentheses included, so the fields are counted from the last ')' of the
    line.
    """
    try:
        with open("/proc/%d/stat" % pid, "rb") as stat:
            line = stat.read().decode("utf-8", "replace")
    except OSError:
        return None
    end = line.rfind(")")
    # After the ')' comes field 3, the state; field 22 is the 20th of those.
    fields = line[end + 1:].split() if end >= 0 else []
    if len(fields) < 20 or not fields[19].isdigit():
        return None
    return fields[19]


def claim_marker():
    """The marker of this process's claim, or None if its start time cannot
    be read (no /proc): the clients then run without one."""
    started = process_start_time(os.getpid())
    return None if started is None else "%d:%s" % (os.getpid(), started)


def claim_holder(environ):
    """(pid, state) for the marker of a held claim in `environ`: the pid of
    the gate that holds it and "holder" if a process with that pid and that
    start time exists now; else (None, state) with state "unset" (no
    marker), "malformed" (not <digits>:<digits>) or "stale" (no such
    process). A live process with the pid but another start time is stale:
    the number was reused, and it is no holder."""
    marker = environ.get(CLAIM_ENV)
    if not marker:
        return None, "unset"
    parts = MARKER.fullmatch(marker)
    if parts is None:
        return None, "malformed"
    pid, started = int(parts[1]), int(parts[2])
    now = process_start_time(pid)
    if now is None or int(now) != started:
        return None, "stale"
    return pid, "holder"


def client_env(actor, units):
    """The environment of a client that runs under the claim: the gate's own,
    with the marker of the claim if the gate holds units, and, when tracing,
    the gate's name for the gates the client starts."""
    env = dict(os.environ)
    marker = claim_marker() if units else None
    if marker is not None:
        env[CLAIM_ENV] = marker
    if os.environ.get(TRACE_ENV):
        env[TRACE_PARENT_ENV] = actor
    return env


def child_env(actor):
    """The environment of a run's program: the claim is let go before it
    runs, so it has no marker (a marker in the gate's own environment, one it
    ignored as stale, goes too)."""
    env = dict(os.environ)
    env.pop(CLAIM_ENV, None)
    if os.environ.get(TRACE_ENV):
        env[TRACE_PARENT_ENV] = actor
    return env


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


def uses_remote(args):
    """Whether `args` (the arguments of a command, before a `--`) name
    `--config=remote` or `--config remote`. An option's value, such as
    `--test_arg`'s, is not a flag. The weight does not rest on this being
    right: capped_args bounds the local cpu of whatever it reads as remote."""
    i = 0
    while i < len(args):
        name, equals, value = args[i].partition("=")
        if name in OPTION_VALUES and not equals:
            i += 1
            value = args[i] if i < len(args) else ""
        if name == "--config" and value == "remote":
            return True
        i += 1
    return False


def selected_targets(args):
    """The target patterns of a command's `args`, skipping flags and the
    values of the options in OPTION_VALUES, and the patterns of a
    --target_pattern_file=FILE (one a line, `#` comments, as `bazel help
    build` describes it); None when that file cannot be read. A negative
    pattern is skipped as a flag, which only widens a selection."""
    targets = []
    i = 0
    while i < len(args):
        arg = args[i]
        name, equals, value = arg.partition("=")
        if name == "--target_pattern_file":
            try:
                with open(value, encoding="utf-8") as patterns:
                    lines = [line.strip() for line in patterns]
            except (OSError, UnicodeDecodeError):
                return None
            if not equals:
                return None
            targets.extend(line for line in lines
                           if line and not line.startswith(("#", "-")))
            i += 1
            continue
        if arg in OPTION_VALUES:
            i += 2
            continue
        if not arg.startswith("-"):
            targets.append(arg)
        i += 1
    return targets


# The flags that can move an action or a test onto this machine, from
# Bazel's command-line reference: strategies, the remote executor and its
# local fallback, rewritten execution tags, the local scheduler, workers,
# jobs and resources; and a --config not in FREE_CONFIGS. Any other flag is
# free (russ, 2026-12-14: "Invert to a deny list"); capped_args bounds the
# local CPU of what is read as remote either way.
DENIED_FLAGS = frozenset((
    "--spawn_strategy", "--genrule_strategy", "--test_strategy",
    "--remote_executor", "--noremote_executor", "--remote_local_fallback",
    "--remote_local_fallback_strategy", "--modify_execution_info",
    "--internal_spawn_scheduler", "--jobs", "-j"))
DENIED_PREFIXES = ("--strategy", "--dynamic_", "--worker_", "--local_")
# Options whose value may follow as a separate argument, so that a value
# such as `--test_arg --spawn_strategy=local` is not read as a flag.
SEPARATE_VALUES = OPTION_VALUES | frozenset((
    "--test_output", "--color", "--curses", "--remote_download_regex",
    "--runs_per_test", "--profile", "--target_pattern_file", "--test_summary",
    "--build_event_json_file", "--ui_event_filters", "--explain"))
# .bazelrc: fast and presubmit are each one --test_size_filters line.
FREE_CONFIGS = frozenset(("remote", "fast", "presubmit"))


def denied(name):
    """Whether the flag `name` is on the deny list."""
    return name in DENIED_FLAGS or name.startswith(DENIED_PREFIXES)


def only_free_flags(args):
    """Whether no flag of `args` (before a `--`) is on the deny list, and
    every --config is in FREE_CONFIGS."""
    i = 0
    while i < len(args):
        arg = args[i]
        if arg == "--":
            break
        name, equals, value = arg.partition("=")
        if name == "--config":
            if not equals:
                i += 1
                value = args[i] if i < len(args) else ""
            if value not in FREE_CONFIGS:
                return False
        elif arg.startswith("-") and denied(name):
            return False
        elif name in SEPARATE_VALUES and not equals:
            i += 1
        i += 1
    return True


def weight(argv, guest_check=None, local_check=None, filtered_check=None):
    """Classifies conservatively from argv, without loading a Bazel graph.

    `local_check(targets)` says whether a remote selection reaches anything
    that executes on this machine (selection_runs_locally); without it, or
    when it cannot decide, a remote selection takes REMOTE."""
    command, args = command_parts(argv)
    if command in UNMETERED:
        return 0
    # Unknown or malformed command lines must not turn an unparsed startup
    # option's value into a free invocation. Only known cheap commands pass.
    if command not in HEAVY:
        return FULL
    # A run with its own --script_path runs no program (runs_program): it is
    # a build, and remote like one.
    if (command != "run" or not runs_program(argv)) and uses_remote(args):
        targets = selected_targets(args)
        if filtered_check is not None and filters_out_local(argv):
            local_check = filtered_check
        if (local_check is None or not targets or not only_free_flags(args)
                or local_check(targets)):
            return REMOTE
        return 0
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
    # The F180 row (docs/plan/followups/F180.tsv) prices this exact fast tools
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


# The tags that keep an action or test off a remote executor, as Bazel reads
# them (https://bazel.build/reference/be/common-definitions#common.tags):
# no-remote-exec, no-remote and local, and exclusive, which Bazel runs here.
# The repo sets only no-remote-exec, in BUILD files and in qemu_test.bzl and
# formal/trace.bzl, on tests and on the genrule //tools:cc_toolchain_probe
# (one compiler probe); the others are matched in case a target takes them.
# The query does not follow dependencies: a remote test whose data reaches
# that genrule runs its small action unmetered. A tag list prints "[a, b]".
LOCAL_TAGS = ("(^|[^-a-z_:])(no-remote-exec|no-remote|local|exclusive)"
              "([^-a-z_:]|$)")
FILTERED_TAG = "(^|[^-a-z_:])no-remote-exec([^-a-z_:]|$)"


def filters_out_local(argv):
    """Whether argv is a test or coverage whose last --test_tag_filters
    leaves out the tests tagged no-remote-exec: they are the tests that run
    here, so what is left of a remote selection runs on the executors. On
    2026-12-12 `bazel test --config=remote --test_tag_filters=-no-remote-exec
    -- //tools/...` waited 16 minutes for a full slot it had no use for."""
    command, args = command_parts(argv)
    if command not in ("test", "coverage"):
        return False
    value = None
    i = 0
    while i < len(args) and args[i] != "--":
        name, equals, rest = args[i].partition("=")
        if name == "--test_tag_filters":
            if not equals:
                i += 1
                rest = args[i] if i < len(args) else ""
            value = rest
        i += 1
    return value is not None and "-no-remote-exec" in value.split(",")


def selection_runs_locally(executable, startup, targets, run=subprocess.run,
                           filtered=False):
    """Whether `targets` hold a test or a target tagged to execute here, by
    one unconfigured query over the selection and its tests (no deps
    traversal). A failed query says yes: the gate fails closed.
    `filtered`: the run leaves out the tests tagged no-remote-exec
    (filters_out_local), so only a test that carries another of the tags
    counts.
    Query language: https://bazel.build/query/language#attr"""
    patterns = " ".join('"%s"' % t.replace("\\", "\\\\").replace('"', '\\"')
                        for t in targets)
    if filtered:
        expression = ('let selected = tests(set(%s)) in '
                      'attr(tags, "%s", $selected) except '
                      'attr(tags, "%s", $selected)'
                      % (patterns, LOCAL_TAGS, FILTERED_TAG))
    else:
        expression = ('let selected = set(%s) in '
                      'attr(tags, "%s", tests($selected) + $selected)'
                      % (patterns, LOCAL_TAGS))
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
    # An unmetered remote selection (units 0) keeps the caps of one unit.
    cpus = max(units, 1) * CPUS_PER_UNIT
    boundary = argv.index("--") if "--" in argv else len(argv)
    given = caller_values(argv[startup_end(argv) or 0:boundary])
    caps = ["--local_resources=cpu=" + lowered(given.get("cpu"), cpus, NUMBER),
            "--local_test_jobs=" + lowered(given.get("test_jobs"), TEST_JOBS,
                                           INTEGER)]
    command, args = command_parts(argv[:boundary])
    if runs_program(argv[:boundary]) or not uses_remote(args):
        caps.insert(0, "--jobs=" + lowered(given.get("jobs"), cpus, INTEGER))
    return argv[:boundary] + caps + argv[boundary:]


def runs_program(argv):
    """Whether argv is a `bazel run` whose program the gate runs itself.

    A run that names its own --script_path runs nothing, so it is a build.
    """
    command, args = command_parts(argv)
    return command == "run" and not any(
        arg.split("=", 1)[0] == "--script_path" for arg in args)


def remote_caps(argv):
    """Whether `argv` is a remote build, test or coverage, or a run that only
    builds (runs_program): its local caps
    apply whatever it reserves, even nothing."""
    command, args = command_parts(argv)
    return command in HEAVY and not runs_program(argv) and uses_remote(args)


def client_args(argv, units, script=None):
    """The client's arguments: resource caps, and for a run the script path."""
    if not units and not remote_caps(argv):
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


@contextlib.contextmanager
def reserve(directory, units, flock=fcntl.flock, actor=None, marker=None,
            land=False):
    """Claims atomically under admission and holds admission while it waits.

    A claim that does not fit keeps the units it took and admission, and
    waits on every unit it found occupied at once (_Waits): a thread per unit
    blocks in flock on a file description of its own, and the kernel wakes
    the call when that unit is released, whether its holder ended or was
    killed (flock(2): the lock goes with the last close), so no wake can be
    missed and nothing polls. The claim keeps each unit a thread gets until it
    has its weight. The claims are served in the order of admission, so a
    full-budget one is not overtaken by the lighter ones that come after it
    (flock does not order the callers that wait for admission among
    themselves: flock(2)), and no unit stands idle while the claim waits.
    Nobody else holds a partial claim, since admission is held, and a unit's
    holder needs no admission to release it, unless it is itself waiting for
    a gate its client started (main refuses such a gate: claim_holder). See
    README, "bazel_gate", for what the head-of-line blocking costs.

    A claim calls for admission only when its turn comes (gate_queue): the
    claims of a class are served in the order of their tickets, and a land
    (`land`: the pre-merge run) is served ahead of the claims that have not
    called for admission yet, so that a land is not left to the wake-up order
    of flock for hours (formal/gate_order.tla).

    `marker`: what main made of DCFS_GATE_CLAIM when it was set and named no
    holder ("stale" or "malformed"); it goes on the begin line.
    """
    if not 0 <= units <= UNITS:
        raise ValueError("invalid Bazel slot weight: %s" % units)
    actor = actor or new_actor()
    parent = os.environ.get(TRACE_PARENT_ENV)
    trace(actor, "begin", w=units, **({"parent": parent} if parent else {}),
          **({"marker": marker} if marker else {}))
    with _claim(directory, units, flock, actor, land) as held:
        try:
            yield held
        finally:
            # Before the descriptors close: the order of the lines is the
            # order of the locks.
            trace(actor, "released")


# A landing (tools/history_gate.sh sets LANDING_ENV for every Bazel command
# under it) takes no unit: it holds the one landing lock instead, so it never
# waits behind a test run, only behind another landing. On 2026-12-12 a
# docs-only landing waited 55 minutes for units that exploratory runs held
# (russ: "this is unacceptable. I want this fixed. Now."). The cost is one
# landing's load on top of the units': its caps are those of its weight.
LANDING_ENV = "DCFS_BAZEL_GATE_LANDING"
# Two landings run at once, and a landing's command that runs nothing here
# (weight 0) takes no lock: on 2026-12-12 one landing's whole-tree run held
# the single lock for 19 minutes while it waited on the executors, and the
# fix of a red test waited behind it.
LANDING_LOCKS = 2


@contextlib.contextmanager
def landing_lane(directory, units=FULL, flock=fcntl.flock, actor=None):
    """Holds one of the landing locks for the client's lifetime, or none for
    a command of weight 0. The first free lock is taken; with none free it
    waits for the first. flock(2): the lock goes with the last close, so a
    killed landing leaves nothing held."""
    if not units:
        yield
        return
    directory.mkdir(parents=True, exist_ok=True)
    with contextlib.ExitStack() as locks:
        files = [locks.enter_context(open(directory / ("landing-%d" % n),
                                          "a", encoding="utf-8"))
                 for n in range(LANDING_LOCKS)]
        for n, lock in enumerate(files):
            try:
                flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except BlockingIOError:
                continue
        else:
            n = 0
            flock(files[0].fileno(), fcntl.LOCK_EX)
        trace(actor, "take", f="landing-%d" % n)
        try:
            yield
        finally:
            trace(actor, "released")


@contextlib.contextmanager
def _claim(directory, units, flock, actor, land=False):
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
            names = {lock.fileno(): pathlib.Path(lock.name).name
                     for lock in locks + [admission]}
            # The waits of the queue are not steps of formal/gate.tla
            # (gate_order.tla models them), so they are not traced.
            queue_flock = flock
            if os.environ.get(TRACE_ENV):
                flock = traced_flock(flock, actor, names)

            held = []

            def scan():
                """Tries each unit not held, without blocking, until the
                claim has its units; returns the locks found occupied."""
                occupied = []
                for lock in locks:
                    if len(held) == units:
                        break
                    if lock.fileno() in held:
                        continue
                    try:
                        flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
                    except BlockingIOError:
                        occupied.append(lock)
                    else:
                        held.append(lock.fileno())
                return occupied

            def claim():
                flock(admission.fileno(), fcntl.LOCK_EX)
                occupied = scan()
                if len(held) != units:
                    # Admission is held, so no other claim holds a partial
                    # one beside this: the units held stay held across the
                    # wait. Every unit not held was found occupied, and a
                    # thread waits on each, so every release reaches the
                    # claim. An exception, such as a signal's
                    # AdmissionCancelled, leaves the claim to the closing of
                    # the descriptors in the ExitStack below, which releases
                    # the units and admission (flock(2) above).
                    trace(actor, "wait", fs=[names[lock.fileno()]
                                             for lock in occupied])
                    waits = _Waits(flock, names)
                    try:
                        for lock in occupied:
                            waits.start(directory / names[lock.fileno()])
                        while len(held) != units:
                            got = waits.take(stack)
                            trace(actor, "take", f=names[got.fileno()])
                            held.append(got.fileno())
                    finally:
                        waits.stop()
                flock(admission.fileno(), fcntl.LOCK_UN)

            # The ticket is let go of with admission, and not before: the
            # next claim of the class calls for admission then.
            with gate_queue.turn(directory, land, queue_flock):
                claim()
        yield list(held)


class _Waits:
    """The wait of a claim that does not fit: a thread per unit found
    occupied, each blocked in flock(LOCK_EX) on an open file description of
    its own (flock(2): "these file descriptors are treated independently"),
    and the claim's thread waiting for the first of them to get its lock.

    A thread blocked in flock cannot be stopped: a flock that a signal
    interrupts is retried unless the handler raised ("If the signal handler
    returns successfully, the Python wrapper retries the system call
    automatically", https://peps.python.org/pep-0475/#proposal), and "Python
    signal handlers are always executed in the main Python thread"
    (https://docs.python.org/3.12/library/signal.html#signals-and-threads).
    Closing its descriptor does not wake it either: the call holds a
    reference to the file until it returns (fs/locks.c, the flock system
    call's `CLASS(fd, f)(fd)`). So the waits that lose are not stopped: each
    blocks until its unit is free, and if the claim waits no more (stop: it
    has its weight, or it ended by an exception), lets go of the lock it got
    at once and ends. Those threads hold nothing of the claim; they end when
    their unit is released, or with the process.

    A wait that lost may wake while the process exits, and a thread that
    takes the GIL back once the interpreter finalizes is ended where it
    stands ("will terminate the thread", https://docs.python.org/3.12/c-api/
    init.html#c.PyEval_RestoreThread): what it leaves undone, the exit does
    (the lock goes with the last close: flock(2)). So a wait touches no
    object the exit needs: its file is unbuffered (a buffered one takes a
    lock: https://docs.python.org/3.12/library/io.html#multi-threading),
    the trace's lines are os.write's of a descriptor of the line's own
    (trace), and nothing it raises leaves the thread (_wait).
    """

    def __init__(self, flock, names):
        self._flock = flock
        self._names = names
        self._ready = threading.Condition()
        self._locked = []      # files a thread locked for the claim
        self._error = None     # what a thread raised while the claim waited
        self._waiting = True

    def start(self, path):
        """Starts the wait on `path`, in a thread that owns the new file."""
        # Unbuffered: a FileIO, the descriptor and no lock of its own; its
        # close is idempotent, so the claim's stack and stop may both close
        # it (take). https://docs.python.org/3.12/library/functions.html#open
        file = open(path, "ab", buffering=0)
        self._names[file.fileno()] = path.name
        started = False
        try:
            # man 7 signal: "A process-directed signal may be delivered to
            # any one of the threads that does not currently have the signal
            # blocked"; man 3 pthread_create: "The new thread inherits a copy
            # of the creating thread's signal mask". Blocked in the waits, a
            # signal reaches this thread, where its handler runs and raises
            # out of take's wait ("Lock acquisition can now be interrupted by
            # signals on POSIX", https://docs.python.org/3.12/library/
            # threading.html#threading.Lock.acquire); a signal taken by a
            # waiting thread would wait until this one ran Python again.
            mask = signal.pthread_sigmask(signal.SIG_BLOCK,
                                          signal.valid_signals())
            try:
                threading.Thread(target=self._wait, args=(file,),
                                 daemon=True).start()
                started = True
            finally:
                signal.pthread_sigmask(signal.SIG_SETMASK, mask)
        finally:
            if not started:
                file.close()

    def _wait(self, file):
        """The thread of a wait. What it raises once the claim waits no more
        has nobody to go to, and the close that lets go of the lock is done
        (_drop's finally); out of the thread it would go to
        threading.excepthook, which prints on sys.stderr ("the exception is
        printed out on sys.stderr", https://docs.python.org/3.12/library/
        threading.html#threading.excepthook), a buffered stream that the
        exit flushes (https://docs.python.org/3.12/library/sys.html#sys.exit,
        "an error flushing buffered data in the standard streams"): a thread
        inside it then aborts the interpreter (-6: bazel_gate_test.py,
        SlotsTest.start)."""
        try:
            self._lock(file)
        except BaseException:
            pass

    def _lock(self, file):
        try:
            self._flock(file.fileno(), fcntl.LOCK_EX)
        except BaseException as error:
            # Anything a wait raises ends the claim's wait with it: a claim
            # that waited on a thread that is gone could wait for ever. The
            # claim hears of it before the close, which may raise too.
            with self._ready:
                if self._waiting:
                    self._error = error
                    self._ready.notify()
            file.close()
            return
        with self._ready:
            if self._waiting:
                self._locked.append(file)
                self._ready.notify()
                return
        self._drop(file)

    def _drop(self, file):
        """Lets go of a lock a thread got for a claim that waits no more."""
        try:
            self._flock(file.fileno(), fcntl.LOCK_UN)
        except OSError:
            pass  # The close below lets go of the lock all the same.
        finally:
            file.close()

    def take(self, stack):
        """Waits for a thread to get its lock, and returns its file, which
        `stack` (the claim's) closes; raises what a thread raised."""
        with self._ready:
            while not self._locked and self._error is None:
                self._ready.wait()
            if self._error is not None:
                raise self._error
            # The claim's before it leaves the list: an exception between
            # the two leaves it to stop and to the stack, not to nobody.
            got = stack.enter_context(self._locked[0])
            del self._locked[0]
            return got

    def stop(self):
        """The claim waits no more: the threads that get a lock from now on
        let go of it, and so does this one, of the locks not taken."""
        with self._ready:
            self._waiting = False
            left, self._locked = self._locked, []
        for file in left:
            self._drop(file)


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
    actor = new_actor()
    holder, marker = claim_holder(os.environ)
    if holder is not None:
        # At once: no weight is read (that may run a query), no handler is
        # installed and no unit or admission is touched.
        parent = os.environ.get(TRACE_PARENT_ENV)
        trace(actor, "refused", holder=holder,
              **({"parent": parent} if parent else {}))
        print("bazel_gate: refusing to start: a gate started under a held "
              "claim would wait for units its own parent holds (pid %d holds "
              "the claim: %s=%s). It would wait for admission behind the "
              "claim at the head of the line, which waits for those units, "
              "and give no answer (docs/rules/process/fail-no-answer.md). "
              "The claim of a `bazel run` is let go before its program "
              "starts, and the gate holds the machine's load "
              "(docs/rules/process/parallelism-and-budget.md): start Bazel "
              "from the program of a run, not from a client of the gate."
              % (holder, CLAIM_ENV, os.environ[CLAIM_ENV]), file=sys.stderr)
        return 1
    loop = exec_loop(executable, os.environ)
    if loop is not None:
        print("bazel_gate: " + loop, file=sys.stderr)
        return 1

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
                    executable, startup, targets),
                local_check=lambda targets: selection_runs_locally(
                    executable, startup, targets),
                filtered_check=lambda targets: selection_runs_locally(
                    executable, startup, targets, filtered=True))
        if units > 0:
            refusal = space_refusal(OUTPUT_ROOT)
            if refusal:
                print("bazel_gate: refusing to start: " + refusal,
                      file=sys.stderr)
                return 1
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
                command, close_fds=True, env=client_env(actor, units),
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
            if os.environ.get(LANDING_ENV):
                claim = landing_lane(directory, units, actor=actor)
            else:
                claim = reserve(
                    directory, units, actor=actor, land=recorded,
                    **({"marker": marker} if marker != "unset" else {}))
            with claim:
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
                        [executable] + client, close_fds=True,
                        env=client_env(actor, units))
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
