#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Supervises a Bazel client: the disk check and signal forwarding.

Run with python3 -I tools/agents/bazel_gate.py [bazel|bazelisk|PATH] ARGS.
The wrapper runs only the Bazel launcher (bazelisk) whose sha256 is the pin
below, found on PATH or in ~/.cache/dcfs, or downloaded and verified
(resolve_launcher). A command that may run an action is refused while the
output base's disk is short of space (space_refusal), and a test or coverage
command that sets --test_timeout is refused (test_limit_refusal); a coverage
command, and a sanitizer's, runs in an output base of its own (apart), and a
build says of which commit it is and who runs it (described); an accepted
command starts its client at once, at nice 10 (lower_priority) and in the CPU
group of the lanes (lanes_slice): nothing queues, nothing is counted. The
wrapper forwards SIGINT, SIGTERM, SIGHUP and SIGQUIT to the client and returns
its status; a `bazel run`'s program it runs itself, and a signal before the
program may start cancels the program (exit 128+N).
The disk check and the pin are always on: no environment variable or argument
turns either off (russ, F214, "no escape hatch"; 2026-12-19, "pin the
launcher").
"""

import argparse
import contextlib
import getpass
import hashlib
import os
import pathlib
import shutil
import signal
import subprocess
import sys
import tempfile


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
SPACE_FIX = ("; fix: delete nothing yourself: stop, and tell Integration, "
             "who may clean the output base of a checkout that will never be "
             "used again (a live lane's goes to russ); see "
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


# The pinned Bazel launcher (russ, 2026-12-19: "pin the launcher"). One pin:
# .github/ci/prepare.sh reads these three lines (tools/agents/README.md,
# "bazel_gate"), and history_gate copies this file with the rest of
# tools/agents, so the pin travels with the wrapper. To update, change the
# version and the hash together: the hash is the release's own
# bazelisk-linux-amd64.sha256.
# https://github.com/bazelbuild/bazelisk/releases
PIN_VERSION = "v1.29.0"
PIN_SHA256 = "5a408715e932c0250d28bd84555f12edbf70117de42f9181691c736eacc4a992"
PIN_URL = "https://github.com/bazelbuild/bazelisk/releases/download/{version}/bazelisk-linux-amd64"


class Refusal(Exception):
    """A launcher the wrapper will not run; the text says what to do."""


class DownloadFailed(Exception):
    """The release could not be fetched; the text says why."""


def sha256_of(path):
    """The sha256 of the file `path` in hex; raises OSError."""
    digest = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def fetch_url(url, out):
    """Writes the bytes of `url` (https, or file: for tests) to `out`."""
    # Imported here: bash_guard imports this module on every hook call, and
    # the two modules cost about 35 ms.
    # https://docs.python.org/3/library/urllib.request.html#urllib.request.urlopen
    import urllib.request
    with urllib.request.urlopen(url) as response:
        shutil.copyfileobj(response, out)


def release_url():
    return PIN_URL.replace("{version}", PIN_VERSION)


def not_the_pin(what, got):
    return ("refusing to run %s: its sha256 is %s, not %s (the pin of "
            "bazelisk %s, tools/agents/bazel_gate.py)"
            % (what, got, PIN_SHA256, PIN_VERSION))


def install_launcher(directory, fetch=fetch_url):
    """Downloads the pinned release into `directory` as bazelisk-VERSION.

    The bytes go to a temporary name of their own in `directory`, are
    checked against the pin, and are renamed into place: rename(2) is
    atomic, so two wrappers that download at once each end with a verified
    file (the later rename replaces the earlier with the same bytes), and no
    reader ever sees a partial one. Raises DownloadFailed if the fetch
    fails, Refusal if the bytes are not the pin; either way nothing is left.
    https://man7.org/linux/man-pages/man2/rename.2.html
    """
    import http.client  # only a download needs it (see fetch_url)
    final = os.path.join(directory, "bazelisk-" + PIN_VERSION)
    os.makedirs(directory, exist_ok=True)
    handle, temporary = tempfile.mkstemp(
        prefix=os.path.basename(final) + ".", suffix=".tmp", dir=directory)
    try:
        with os.fdopen(handle, "wb") as out:
            try:
                fetch(release_url(), out)
            except (OSError, ValueError, http.client.HTTPException) as error:
                raise DownloadFailed(
                    "downloading %s failed: %s" % (release_url(), error)
                ) from error
            out.flush()
            os.fsync(out.fileno())
        os.chmod(temporary, 0o755)
        got = sha256_of(temporary)
        if got != PIN_SHA256:
            raise Refusal(
                "refusing the download of %s: its sha256 is %s, not %s (the "
                "pin of bazelisk %s, tools/agents/bazel_gate.py). Nothing "
                "was installed. Fix: run again, and if it repeats check "
                "that the pin is right and that no proxy answers for the "
                "release." % (release_url(), got, PIN_SHA256,
                              PIN_VERSION))
        os.replace(temporary, final)
        temporary = None
    finally:
        if temporary is not None:
            with contextlib.suppress(FileNotFoundError):
                os.unlink(temporary)


def resolve_launcher(name, path_env, cache_dir, fetch=fetch_url):
    """The path of the launcher to run, whose sha256 is the pin.

    `name` with a "/" is that file, held to the pin. Otherwise, in order: the
    first file named `name` on `path_env` whose hash is the pin (a file with
    another hash, a shim or the real bazelisk 1.25.0, is skipped, never
    run); the copy in `cache_dir`, which is refused if its hash is not the
    pin; and the pinned release downloaded there. Raises Refusal.
    """
    fix = ("Fix: leave the launcher out of the command, and the wrapper "
           "uses its own verified copy (tools/agents/README.md, "
           "\"bazel_gate\").")
    if "/" in name:
        try:
            got = sha256_of(name)
        except OSError as error:
            raise Refusal(
                "refusing to run %s: it cannot be read (%s); the wrapper "
                "runs only the Bazel launcher whose sha256 is %s (bazelisk "
                "%s). %s" % (name, type(error).__name__, PIN_SHA256,
                             PIN_VERSION, fix)) from error
        if got != PIN_SHA256:
            raise Refusal("%s. %s" % (not_the_pin(name, got), fix))
        return name
    other = []
    for entry in path_env.split(os.pathsep):
        candidate = os.path.join(entry, name) if entry else None
        if candidate is None or not (os.path.isfile(candidate) and
                                     os.access(candidate, os.X_OK)):
            continue
        try:
            got = sha256_of(candidate)
        except OSError:
            continue
        if got == PIN_SHA256:
            return candidate
        other.append("%s sha256 %s" % (candidate, got))
    cached = os.path.join(cache_dir, "bazelisk-" + PIN_VERSION)
    if os.path.lexists(cached):
        try:
            got = sha256_of(cached)
        except OSError as error:
            raise Refusal(
                "refusing to run %s: it cannot be read (%s). Fix: delete "
                "the file and run again: the wrapper downloads the pinned "
                "release." % (cached, type(error).__name__)) from error
        if got != PIN_SHA256:
            raise Refusal(
                "%s. Fix: delete the file and run again: the wrapper "
                "downloads the pinned release." % not_the_pin(cached, got))
        return cached
    try:
        install_launcher(cache_dir, fetch)
    except DownloadFailed as error:
        raise Refusal(
            "no Bazel launcher with sha256 %s (bazelisk %s) is on PATH or "
            "at %s%s; %s. Fix: connect to the network and run again, or "
            "copy that release to %s yourself." % (
                PIN_SHA256, PIN_VERSION, cached,
                " (found on PATH, not the pin: %s)" % "; ".join(other)
                if other else "", error, cached)) from error
    return cached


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


def test_limit_refusal(argv):
    """Why `argv` may not set --test_timeout, or None.

    The action that the remote executors cache holds the test's limit, so a
    result made with another limit than the target's own is an entry nobody
    else looks up: every other lane and the history gate run the test again,
    while this lane shows it as cached. Measured on 2026-12-23: 318 of the 321
    tests one gate ran. With --nocache_test_results nothing is shared anyway.
    """
    command, args = command_parts(argv)
    if command not in ("test", "coverage") or (
            "--nocache_test_results" in args) or not any(
                arg.split("=", 1)[0] == "--test_timeout" for arg in args):
        return None
    return ("--test_timeout makes results that no other lane and no gate can "
            "take from the shared cache: they run every test again. Fix: "
            "leave the flag out, each target has a limit; give a target that "
            "needs longer a longer `timeout` in its BUILD file; to hunt a "
            "hang, add --nocache_test_results (tools/agents/README.md, "
            "bazel_gate)")


# What keeps coverage and the sanitizers apart. The links are the workspace's
# bazel-coverage-out and so on: tools/diff_coverage/check_main.cc and
# history_gate_main.cc read the report through them. A landing's coverage
# analysis takes 4 s on a live server and took 150 to 440 s on a new one, so a
# coverage server stays for 90 minutes idle: at 15, the four lanes that land
# began 26 times with a new one in the first 13 hours of 2026-12-26, 17 of them
# within 75 minutes of the last one's end. One holds 1 to 2.5 GB, so a lane that
# does not land ends its own after the run. A sanitizer's ends after 15 minutes:
# at 14:20 on 2026-12-24, 23 servers held 42 GB of the machine's 62, and its
# load was 200.
APART_IDLE_SECS = {"coverage": 5400, "sanitizer": 900}
SANITIZERS = ("asan", "ubsan", "msan", "tsan")


def names_a_sanitizer(args):
    """Whether a command's arguments, up to `--`, name a sanitizer's config."""
    configs = {"--config=" + name for name in SANITIZERS}
    before = args[:args.index("--")] if "--" in args else args
    return any(arg in configs or (arg == "--config" and value in SANITIZERS)
               for arg, value in zip(before, [*before[1:], ""]))


def apart(argv, directory):
    """(argv, what to tell the user), a coverage or sanitizer command put in an
    output base of its own.

    A Bazel server holds the analysis of one configuration. Coverage's and a
    sanitizer's are others, so a run in the lane's own base discarded the
    analysis of every other command, and the next command discarded that one's:
    coverage was 66 of the 130 analyses discarded on 2026-12-23 between 21:18
    and 23:00, and the sanitizers 108 of 189 in nine hours of 2026-12-24. The
    three share a base, since a lane mostly runs one of them. A command that
    names its --output_base keeps it and gets no links (CI's coverage job: its
    runner has one configuration, and its toolchain is in the default base);
    for the same reason a sanitizer's job on a GitHub runner stays there.
    """
    command, args = command_parts(argv)
    if command == "coverage":
        kind = "coverage"
    elif names_a_sanitizer(args) and "GITHUB_ACTIONS" not in os.environ:
        kind = "sanitizer"
    else:
        return argv, ""
    at = startup_end(argv)
    if any(arg.startswith("--output_base=") for arg in argv[:at]):
        return argv, ""
    # Bazel's own rule: the workspace is the nearest directory upwards with a
    # MODULE.bazel, and its output base is named by the MD5 of its path.
    # https://bazel.build/remote/output-directories#layout
    workspace = next((top for top in (directory, *directory.parents)
                      if (top / "MODULE.bazel").is_file()), None)
    if workspace is None:
        return argv, ""
    digest = hashlib.md5(str(workspace).encode(), usedforsecurity=False)
    base = OUTPUT_ROOT / ("_bazel_" + getpass.getuser()) / (
        "%s-%s" % (digest.hexdigest(), kind))
    links = "bazel-%s-" % kind
    said = "" if kind == "coverage" else (
        "bazel_gate: a sanitizer's build has its own output base: its logs "
        "are in %stestlogs, not bazel-testlogs" % links)
    return ["--output_base=%s" % base,
            "--max_idle_secs=%d" % APART_IDLE_SECS[kind], *argv[:at + 1],
            "--symlink_prefix=" + links, *argv[at + 1:]], said


# The commands that build, and so stand on BuildBuddy with their metadata.
DESCRIBED = frozenset(("build", "coverage", "run", "test"))


def source_of(environ):
    """Which of our kinds of checkout runs this, as a tag on BuildBuddy."""
    if "GITHUB_ACTIONS" in environ:
        return "github"
    if "HISTORY_GATE_JUDGE" in environ:
        return "gate"
    if "CLAUDE_CODE_REMOTE" in environ:
        return "cloud"
    return "lane"


def described(argv, directory):
    """argv, with the commit, the branch and the source of a build in the flags
    that BuildBuddy shows and filters by. They reach the build event stream
    alone and are part of no action's key. On a GitHub runner BuildBuddy reads
    commit and branch from the environment, as it does for no other source.
    https://www.buildbuddy.io/docs/guide-metadata
    """
    command, _ = command_parts(argv)
    top = next((top for top in (directory, *directory.parents)
                if (top / ".git").exists()), None)
    if command not in DESCRIBED or top is None:
        return argv
    said = {"TAGS": source_of(os.environ)}
    if "GITHUB_ACTIONS" not in os.environ:
        # The commit, then the branch, which is `HEAD` where none is checked
        # out. git fails in a repository with no commit.
        asked = subprocess.run(
            ["git", "-C", top, "rev-parse", "HEAD", "--abbrev-ref", "HEAD"],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
            check=False)
        if asked.returncode == 0:
            said["COMMIT_SHA"], branch = asked.stdout.split()
            if branch != "HEAD":
                said["BRANCH_NAME"] = branch
    at = startup_end(argv) + 1
    return [*argv[:at],
            *("--build_metadata=%s=%s" % pair for pair in said.items()),
            *argv[at:]]


def others_running(here, proc="/proc"):
    """The line that says how many other checkouts than `here` run a Bazel
    client now, or None where none does. It stops nothing: three sessions
    share the machine, each sees its own lanes alone, and twice on 2026-12-24
    Bazel ran in 13 of them at a load of 100 to 200 (russ approved this line
    that day; the queue that once admitted commands is gone, F1619)."""
    checkouts = set()
    try:
        pids = [name for name in os.listdir(proc) if name.isdigit()]
        load = pathlib.Path(proc, "loadavg").read_text(encoding="ascii")
    except OSError:
        return None
    for pid in pids:
        try:
            argv = pathlib.Path(proc, pid, "cmdline").read_bytes().split(b"\0")
            if os.path.basename(argv[0]) == b"bazel":
                checkouts.add(os.readlink(os.path.join(proc, pid, "cwd")))
        except OSError:
            continue  # It ended meanwhile, or is another user's.
    checkouts.discard(str(here))
    if not checkouts:
        return None
    cpus = os.cpu_count()
    said = "bazel_gate: Bazel runs in %d other checkout%s now (load %.0f on " \
        "%d CPUs)" % (len(checkouts), "s" if len(checkouts) > 1 else "",
                      float(load.split()[0]), cpus)
    if len(checkouts) >= cpus:
        said += (": that is as many as this machine carries; start only what "
                 "cannot wait")
    return said


def runs_program(argv):
    """Whether argv is a `bazel run` whose program the wrapper runs itself.

    A run that names its own --script_path runs nothing, so it is a build.
    """
    command, args = command_parts(argv)
    return command == "run" and not any(
        arg.split("=", 1)[0] == "--script_path" for arg in args)


# Keeps Bazelisk from the checkout's tools/bazel, which does what this gate does
# and may be that of the range that the history gate judges
# (https://github.com/bazelbuild/bazelisk, "tools/bazel").
SKIP_WRAPPER = "BAZELISK_SKIP_WRAPPER"


def lanes_slice(path_env, runtime, cgroup=pathlib.Path("/proc/self/cgroup")):
    """The words that start a client in the CPU group the lanes share.

    A server keeps the group its client is born in. The landing's group
    (dcfs-landing-PID.scope, tools/history_gate_main.cc, "CPU group") weighs
    only against its siblings in the user manager's app.slice, so this slice
    is one of them ("app-" nests it there), with the default weight 100. In
    the login session's scope the other lanes' servers took 4.0 of 8 cores
    and the landing got 3.0, whatever its weight (2026-12-26).
    https://www.freedesktop.org/software/systemd/man/latest/systemd-run.html

    Empty for a client of the landing, whose server belongs to its group, and
    where no user manager runs (a runner of CI, a container). `runtime` is the
    user's runtime directory, which an agent's shell may not name.
    """
    program = shutil.which("systemd-run", path=path_env)
    if (not program
            or not os.path.exists(os.path.join(runtime, "systemd/private"))
            or "/dcfs-landing-" in cgroup.read_text(encoding="utf-8")):
        return []
    return ["/usr/bin/env", "XDG_RUNTIME_DIR=" + runtime,
            program, "--user", "--scope", "--quiet", "--collect",
            "--slice=app-dcfs_lanes.slice", "--"]


def lower_priority():
    """Sets this process, a client about to start, to nice 10 at least.

    The server that it starts and the server's actions inherit that, so the
    sessions' own commands go first. At nice 0 bash_guard, 0.2 s of CPU, took
    7 to 9 s behind some 100 analysis threads, and its limit is 10 s; with the
    servers at 10 it took 1.3 s (2026-12-26).
    https://man7.org/linux/man-pages/man2/setpriority.2.html
    """
    os.setpriority(os.PRIO_PROCESS, 0,
                   max(10, os.getpriority(os.PRIO_PROCESS, 0)))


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
        if "GITHUB_ACTIONS" not in os.environ:
            others = others_running(pathlib.Path.cwd())
            if others:
                print(others, file=sys.stderr)
    refusal = test_limit_refusal(bazel_args)
    if refusal:
        print("bazel_gate: refusing to start: " + refusal, file=sys.stderr)
        return 1

    bazel_args, said = apart(bazel_args, pathlib.Path.cwd())
    if said:
        print(said, file=sys.stderr)
    bazel_args = described(bazel_args, pathlib.Path.cwd())

    # The launcher is resolved after the room is known and before any
    # handler or client: only a file with the pinned hash is ever run.
    try:
        executable = resolve_launcher(
            executable, os.environ.get("PATH", os.defpath),
            os.path.expanduser("~/.cache/dcfs"))
    except Refusal as refusal:
        print("bazel_gate: " + str(refusal), file=sys.stderr)
        return 1

    try:
        child = None
        # A signal that comes while no client exists yet waits here, and is
        # sent to the client once it is bound.
        pending = []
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

        # https://docs.python.org/3/library/signal.html#signal.signal
        # Unknown native handlers are reported as None, not restorable values.
        with contextlib.ExitStack() as handlers:
            for signum in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP,
                           signal.SIGQUIT):
                previous = signal.signal(signum, forward)
                handlers.callback(signal.signal, signum,
                                  previous if previous is not None
                                  else signal.SIG_DFL)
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
            # Popen's close_fds keeps descriptors of the gate out of a Bazel
            # server that outlives the client.
            # https://docs.python.org/3/library/subprocess.html#subprocess.Popen
            # systemd-run --scope becomes the client: the pid is the same.
            with subprocess.Popen(
                    lanes_slice(os.environ.get("PATH", os.defpath),
                                "/run/user/%d" % os.getuid())
                    + [executable] + client,
                    close_fds=True, preexec_fn=lower_priority,
                    env={**os.environ, SKIP_WRAPPER: "true"}) as process:
                child = process
                for signum in pending:
                    child.send_signal(signum)
                pending.clear()
                status = child.wait()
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
    except (OSError, ValueError) as error:
        print("bazel_gate: %s: %s" % (executable, error), file=sys.stderr)
        return 1
    # Popen returns -N for a client killed by signal N; Bash maps it to 128+N
    # (https://www.gnu.org/software/bash/manual/html_node/Exit-Status.html).
    return status if status >= 0 else 128 - status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
