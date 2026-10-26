#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Host-wide weighted admission for Bazel clients.

Run with python3 -I tools/agents/bazel_gate.py [bazel|bazelisk] ARGS.
Heavy and unrecognized commands reserve units; known cheap commands do not.
"""

import argparse
import contextlib
import fcntl
import os
import pathlib
import signal
import subprocess
import sys


HEAVY = frozenset(("build", "test", "run", "coverage"))
UNMETERED = frozenset((
    "query", "cquery", "aquery", "info", "shutdown", "version",
    "help", "license"))
# user.bazelrc: jobs=4, local_test_jobs=2, cpu=4;
# host=8 cores. A full invocation reserves 4 CPUs: 8/4 = 2 full slots.
# One unit is 2 CPUs (the host-test concurrency cap), so the budget is
# 8/2 = 4 units and a full slot costs 4/2 = 2. Light builds must also be
# capped to jobs=2 and cpu=2: merely charging them less while allowing four
# compiler jobs would admit 16 jobs on 8 cores. Append caps after user flags.
UNITS = 4
FULL = 2
CPUS_PER_UNIT = 2
TEST_JOBS = 2
# A single local, host-wide namespace, independent of cwd, lane, HOME and
# TMPDIR. Never unlink these files: flock locks inodes, not pathnames.
LOCK_DIRECTORY = pathlib.Path("/tmp/opencode/dcfs-bazel-slots")

OPTION_VALUES = frozenset((
    "--config", "--test_arg", "--test_filter", "--test_tag_filters",
    "--test_size_filters", "--test_timeout", "--jobs", "-j",
    "--local_test_jobs", "--local_resources", "--define", "--copt",
    "--linkopt", "--platforms", "--test_env", "--action_env"))


def gating_enabled(environ):
    """Off by default until the inherited-lock deadlock is fixed.

    See tools/agents/README.md, bazel_gate.
    """
    return environ.get("DCFS_BAZEL_GATE") == "1"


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


def capped_args(argv, units):
    cpus = units * CPUS_PER_UNIT
    caps = ["--jobs=%d" % cpus, "--local_resources=cpu=%d" % cpus,
            "--local_test_jobs=%d" % TEST_JOBS]
    boundary = argv.index("--") if "--" in argv else len(argv)
    return argv[:boundary] + caps + argv[boundary:]


def client_args(argv, units):
    if not units:
        return argv
    boundary = startup_end(argv)
    if boundary is None:
        # Guessing here could put resource caps in a startup option's value.
        raise ValueError(
            "ambiguous startup options: use --name=value; "
            "bare options other than --batch/--nobatch are not supported")
    return capped_args(argv, units)


@contextlib.contextmanager
def reserve(directory, units, flock=fcntl.flock):
    """Claims atomically under admission; waits on unit events without it.

    Each wake drives one bounded scan, not a timed poll or failed-work retry.
    Full-budget callers may starve behind a steady stream of smaller claims;
    flock provides no FIFO guarantee. See README for this fairness tradeoff.
    """
    if not 0 <= units <= UNITS:
        raise ValueError("invalid Bazel slot weight: %s" % units)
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

            def claim():
                flock(admission.fileno(), fcntl.LOCK_EX)
                held = []
                occupied = []
                try:
                    for lock in locks:
                        try:
                            flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
                        except BlockingIOError:
                            occupied.append(lock)
                        else:
                            held.append(lock.fileno())
                            if len(held) == units:
                                break
                    # Only a failed scan unlocks here, because its files stay
                    # open across the wait. An exception, such as a signal's
                    # AdmissionCancelled, skips this: closing the descriptors
                    # in the ExitStack below is what releases the claims then
                    # (flock(2) above).
                    if len(held) != units:
                        for fd in held:
                            flock(fd, fcntl.LOCK_UN)
                finally:
                    flock(admission.fileno(), fcntl.LOCK_UN)
                if len(held) == units:
                    return held, []
                return [], occupied

            def wait_for_unit(occupied):
                if not occupied:
                    return False
                # No partial claim crosses this wait: otherwise two weighted
                # callers could deadlock even after releasing admission.
                flock(occupied[0].fileno(), fcntl.LOCK_EX)
                flock(occupied[0].fileno(), fcntl.LOCK_UN)
                return True

            held, occupied = claim()
            # Only a completed blocking unit wait carries this event loop;
            # a failed claim never directly schedules another scan.
            while wait_for_unit(occupied):
                held, occupied = claim()
        yield held


def main(argv, directory=LOCK_DIRECTORY):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("args", nargs=argparse.REMAINDER,
                        help="[bazel|bazelisk] startup-options command args")
    # REMAINDER permits Bazel startup options after an explicit executable.
    # With an implicit executable, prepend it before argparse sees flags.
    if argv and os.path.basename(argv[0]) not in ("bazel", "bazelisk"):
        argv = ["bazel"] + argv
    args = parser.parse_args(argv).args
    if not args:
        parser.error("a Bazel command is required")
    executable, bazel_args = args[0], args[1:]

    class AdmissionCancelled(Exception):
        """Unwinds a blocking admission wait before any client exists."""

    try:
        if not gating_enabled(os.environ):
            os.execvp(executable, [executable] + client_args(bazel_args, 0))
            return 0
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

        def forward(signum, frame):
            if child is not None:
                child.send_signal(signum)
            elif launching:
                pending.append(signum)
            else:
                # Raising interrupts flock instead of Python restarting it;
                # reserve's context managers close any partial reservation.
                raise AdmissionCancelled(signum)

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
            with reserve(directory, units):
                # Python open's CLOEXEC default and Popen's close_fds keep
                # server lifetimes out of flock ownership (flock(2), README).
                # Unlike exec plus forced batch, this permits run tools'
                # nested queries.
                # Accept SIGKILL releasing a live client's claim rather than
                # PDEATHSIG machinery that cannot cover descendants (README).
                # https://docs.python.org/3/library/subprocess.html#subprocess.Popen
                launching = True
                with subprocess.Popen(
                        [executable] + client_args(bazel_args, units),
                        close_fds=True) as child:
                    for signum in pending:
                        child.send_signal(signum)
                    status = child.wait()
    except AdmissionCancelled as error:
        # Bash Exit Status: a signal N maps to 128+N. No client ran, so there
        # is no Popen status to convert.
        # https://www.gnu.org/software/bash/manual/html_node/Exit-Status.html
        return 128 + error.args[0]
    except (OSError, ValueError) as error:
        print("bazel_gate: %s: %s" % (executable, error), file=sys.stderr)
        return 1
    # Popen returns -N for a client killed by signal N; Bash maps it to 128+N
    # as above.
    return status if status >= 0 else 128 - status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
