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

  sweep_unit_acceptance.py [--runs N]

Unprivileged, writes only its own scratch directory, opt-in (not a Bazel
test). Its inputs are dashboard_lanes.py's outliving_command and
start_sweep. It prints the result and records it, with the commit it ran
on, in ~/.cache/dcfs/host-acceptance/sweep-unit-COMMIT.json for the merge
record to cite. Exit 0 when every run left the sleeper alive.
"""

import argparse
import json
import os
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_lanes  # noqa: E402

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


def one_run(scratch, number):
    pidfile = os.path.join(scratch, "pid.%d" % number)
    subprocess.run(
        ["systemd-run", "--user", "--wait", "--collect", "--quiet",
         "-p", "Type=oneshot", "-p", "KillMode=control-group",
         sys.executable, "-I", os.path.abspath(__file__), "--inside",
         pidfile], check=True, timeout=120)
    time.sleep(1.5)
    try:
        with open(pidfile, encoding="utf-8") as f:
            pid = int(f.read())
    except (OSError, ValueError):
        return False
    survived = alive(pid)
    if survived:
        os.kill(pid, 15)
    return survived


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--runs", type=int, default=15)
    parser.add_argument("--inside", metavar="PIDFILE", help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    if args.inside:
        inside(args.inside)
        return 0
    with tempfile.TemporaryDirectory(prefix="sweep-unit-") as scratch:
        survived = sum(one_run(scratch, n) for n in range(args.runs))
    commit = subprocess.run(
        ["git", "rev-parse", "HEAD"], capture_output=True, text=True,
        cwd=os.path.dirname(os.path.abspath(__file__)),
        check=False).stdout.strip() or "unknown"
    result = {"commit": commit, "runs": args.runs, "survived": survived,
              "ok": survived == args.runs}
    out = os.path.expanduser("~/.cache/dcfs/host-acceptance")
    os.makedirs(out, exist_ok=True)
    path = os.path.join(out, "sweep-unit-%s.json" % commit[:12])
    with open(path, "w", encoding="utf-8") as f:
        json.dump(result, f)
        f.write("\n")
    print("%d of %d sweeps' detached grandchildren outlived the unit "
          "(%s): %s" % (survived, args.runs, path,
                        "ok" if result["ok"] else "FAILED"))
    return 0 if result["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
