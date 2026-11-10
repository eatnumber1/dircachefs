#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Host acceptance check (docs/rules/process/host-acceptance-check.md): a
detached grandchild of a sweep outlives the oneshot unit that started the
sweep (F824).

The property exists only on the maintainer's host: systemd's KillMode on a
oneshot unit, and the user manager. The check starts a transient oneshot
unit with KillMode=control-group, like dcfs-dashboard-refresh.service; the
unit runs dashboard_lanes.start_sweep on a stand-in sweep that starts a
detached sleeper (start_new_session, as foreman.py --detach and the
drainer do) and exits. After the unit ended, the sleeper must be alive.

  bazel run //tools/agents:sweep_unit_acceptance -- [--runs N] [--record=PATH]
  bazel run //tools/agents:sweep_unit_acceptance -- --stale [--record=PATH]

Unprivileged, writes only its own scratch directory and the record, opt-in
(a manual Bazel target, in no `bazel test //...` and not in CI). Its inputs
are the source of dashboard_lanes.py's outliving_command and start_sweep
and of this check; the digest is the sha256 of those, each length-prefixed.
`--stale` exits 0 when the last record's digest differs (or there is none),
1 when it is current. A run appends one line to the record (default
~/.cache/dcfs/host-acceptance/sweep-unit.log), which a merge record cites:

  sweep_unit_acceptance/1 commit=C tree=clean|dirty digest=D date=T
  result=PASS|FAIL|FAIL-DIRTY survived=K/N

A dirty tree checked no commit: FAIL-DIRTY, exit 1. Exit 0 only on PASS.
"""

import argparse
import datetime
import hashlib
import inspect
import os
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_lanes  # noqa: E402

DEFAULT_RECORD = "~/.cache/dcfs/host-acceptance/sweep-unit.log"
SLEEPER = ("import subprocess, sys; p = subprocess.Popen(['sleep', '30'], "
           "start_new_session=True, stdin=subprocess.DEVNULL, "
           "stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL); "
           "open(sys.argv[1], 'w').write(str(p.pid))")


def inside(pidfile):
    """What the unit runs: the sweep start, as sweep-deferred does it."""
    env = dashboard_lanes.Env.from_environ(os.environ)
    dashboard_lanes.start_sweep(
        env, [sys.executable, "-I", "-c", SLEEPER, pidfile])


def alive(pid):
    try:
        os.kill(pid, 0)
    except OSError:
        return False
    return True


def digest():
    """The sha256 of the check's inputs, each length-prefixed."""
    total = hashlib.sha256()
    for part in (inspect.getsource(dashboard_lanes.outliving_command),
                 inspect.getsource(dashboard_lanes.start_sweep),
                 str(dashboard_lanes.SYSTEMD_RUN_SECONDS), SLEEPER,
                 inspect.getsource(inside)):
        data = part.encode("utf-8")
        total.update(b"%d:" % len(data) + data)
    return total.hexdigest()


def settled(pid, seconds=2.0):
    """Whether `pid` stays alive for `seconds` after the unit ended."""
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if not alive(pid):
            return False
        time.sleep(0.2)
    return True


def one_run(scratch, number):
    pidfile = os.path.join(scratch, "pid.%d" % number)
    subprocess.run(
        ["systemd-run", "--user", "--wait", "--collect", "--quiet",
         "-p", "Type=oneshot", "-p", "KillMode=control-group",
         sys.executable, "-I", os.path.abspath(__file__), "--inside",
         pidfile], check=True, timeout=120)
    # --no-block: the unit ended when the sweep's start was queued, and the
    # sweep itself runs a moment later in its own unit.
    deadline = time.monotonic() + 15
    while not os.path.exists(pidfile) and time.monotonic() < deadline:
        time.sleep(0.1)
    try:
        with open(pidfile, encoding="utf-8") as f:
            pid = int(f.read())
    except (OSError, ValueError):
        return False
    survived = settled(pid)
    if alive(pid):
        os.kill(pid, 15)
    return survived


def git(*argv):
    return subprocess.run(
        ["git", *argv], capture_output=True, text=True, check=False,
        cwd=os.environ.get("BUILD_WORKSPACE_DIRECTORY")
        or os.path.dirname(os.path.abspath(__file__))).stdout.strip()


def last_digest(record):
    try:
        with open(record, encoding="utf-8") as f:
            lines = [line for line in f if "digest=" in line]
    except OSError:
        return None
    for field in (lines[-1].split() if lines else []):
        if field.startswith("digest="):
            return field[len("digest="):]
    return None


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--runs", type=int, default=15)
    parser.add_argument("--record", default=DEFAULT_RECORD)
    parser.add_argument("--stale", action="store_true")
    parser.add_argument("--inside", metavar="PIDFILE", help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    if args.inside:
        inside(args.inside)
        return 0
    record = os.path.expanduser(args.record)
    if args.stale:
        return 1 if last_digest(record) == digest() else 0
    with tempfile.TemporaryDirectory(prefix="sweep-unit-") as scratch:
        survived = sum(one_run(scratch, n) for n in range(args.runs))
    clean = not git("status", "--porcelain")
    result = ("PASS" if survived == args.runs else "FAIL") if clean \
        else "FAIL-DIRTY"
    line = ("sweep_unit_acceptance/1 commit=%s tree=%s digest=%s date=%s "
            "result=%s survived=%d/%d" % (
                git("rev-parse", "HEAD") or "unknown",
                "clean" if clean else "dirty", digest(),
                datetime.datetime.now(datetime.timezone.utc).strftime(
                    "%Y-%m-%dT%H:%M:%SZ"), result, survived, args.runs))
    os.makedirs(os.path.dirname(record), exist_ok=True)
    with open(record, "a", encoding="utf-8") as f:
        f.write(line + "\n")
    print(line)
    return 0 if result == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
