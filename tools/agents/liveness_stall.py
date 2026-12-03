#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Which foremen are stalled (tools/agents/README.md, "liveness_stall").

    python3 -I tools/agents/liveness_stall.py --repo MAIN --lanes-dir DIR \\
        --records DASHBOARD_DIR --snapshot FILE --roster FILE --out FILE \\
        [--main-ref main] [--proc /proc]

A foreman is stalled when a step of its lanes has a MERGE-class verdict (the
deciding reviewer's, and every role's latest round passing: review_verdict)
whose tip is not on main, and nothing shows it moving: no live foreman run on
its lane (a process whose command line names the lane directory), no new
commit on the branch and no landing of it since the previous
check's snapshot. The word moving is written only for one of those three; a
foreman with none is idle, and an idle foreman with a MERGE step unlanded is
stalled. Escalation counts checks, not time: stalled at two consecutive
checks sets `escalate`, which Main hears of through the liveness collector of
dashboard.py.

Every word of a report comes from evidence read now (git, the verdict
records, the process table) and from the previous snapshot; nothing is
carried over from an earlier liveness.json, whose notes are claims, not
evidence. The roster names each foreman and its lanes, and says whether a
foreman is interactive (russ's own session: exempt), paused or retired.
"""

import argparse
import datetime
import json
import os
import sys

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import premerge  # noqa: E402
import dashboard  # noqa: E402
import review_verdict  # noqa: E402

MOVING = "moving"
IDLE = "idle"
STALLED = "stalled"
# The roster modes that take a foreman out of the check, and the state each
# is reported as (interactive: a live session of russ's, never headless).
EXEMPT_STATES = {"interactive": "alive", "paused": "paused",
                 "retired": "retired"}
# Consecutive stalled checks that escalate.
ESCALATE_AFTER = 2
SHORT = 9
PROC = "/proc"
# The C++ foreman's own command, `foreman launch --lane=DIR ...`.
CPP_FOREMAN = "foreman"
LANE_FLAG = "--lane"


class StallError(Exception):
    """A reading is no answer; the message is why
    (docs/rules/process/fail-no-answer.md)."""


def cpp_foreman_lane(argv):
    """The `--lane=DIR` or `--lane DIR` of a `foreman launch` command line,
    or None for any other."""
    if (len(argv) < 2 or os.path.basename(argv[0]) != CPP_FOREMAN or
            argv[1] != "launch"):
        return None
    rest = iter(argv[2:])
    for arg in rest:
        name, equals, value = arg.partition("=")
        if name == LANE_FLAG:
            return value if equals else next(rest, None)
    return None


def run_lane(argv):
    """The lane directory a foreman command line names, or None for any
    other command: foreman.py's second positional argument (dashboard.
    parse_foreman_argv, the one reading of that command line) or the C++
    foreman's --lane."""
    parsed = dashboard.parse_foreman_argv(argv)
    if parsed is not None:
        return parsed["lane"] or None
    return cpp_foreman_lane(argv)


def live_lanes(proc_root=PROC):
    """The real paths of the lane directories that running foreman commands
    name, by `proc_root`/PID/cmdline; a relative lane is read against the
    process's own working directory. A process that exits while it is read
    is no evidence either way."""
    lanes = set()
    try:
        pids = os.listdir(proc_root)
    except OSError as error:
        raise StallError("the process table %s cannot be read: %s" %
                         (proc_root, error))
    for pid in pids:
        if not pid.isdigit():
            continue
        where = os.path.join(proc_root, pid)
        try:
            with open(os.path.join(where, "cmdline"), "rb") as f:
                text = f.read().decode(errors="replace")
            lane = run_lane(text.rstrip("\0").split("\0"))
            if lane is None:
                continue
            if not os.path.isabs(lane):
                lane = os.path.join(os.readlink(os.path.join(where, "cwd")),
                                    lane)
        except OSError:
            continue
        lanes.add(os.path.realpath(lane))
    return lanes


def read_snapshot(path):
    """The previous check's snapshot, or None before the first check."""
    try:
        with open(path, encoding="utf-8") as f:
            saved = json.load(f)
    except FileNotFoundError:
        return None
    except (OSError, ValueError) as error:
        raise StallError("the snapshot %s cannot be read: %s" %
                         (path, error))
    if not isinstance(saved, dict):
        raise StallError("the snapshot %s is not an object" % path)
    return saved


def on_main(repo, tip, main_ref):
    """Whether `tip` is an ancestor of `main_ref` in `repo`; a commit main
    has never seen is not."""
    if review_verdict.resolve(repo, tip, "commit") is None:
        return False
    answer = review_verdict.is_ancestor(repo, tip, main_ref)
    if answer is None:
        raise StallError("cannot tell whether %s is on %s in %s" %
                         (tip[:SHORT], main_ref, repo))
    return answer


def has_merge_verdict(records, tree):
    """The MERGE-class verdict of `tree`: the deciding reviewer has recorded
    and the latest round of every recorded role passes."""
    try:
        entries = review_verdict.read_entries(records, tree)
    except review_verdict.RecordError as error:
        raise StallError(str(error))
    roles = review_verdict.rounds_by_role(entries)
    if review_verdict.DECIDING_ROLE not in roles:
        return False
    return all(rounds[-1]["verdict"] in review_verdict.PASSING
               for rounds in roles.values())


def lane_reading(lane, lanes_dir, repo, main_ref, records, before, live):
    """What the evidence says of one lane: its branch, tip, whether the tip
    is on main, whether a MERGE verdict stands on it, and the reasons it is
    moving (none: idle)."""
    path = os.path.join(lanes_dir, "lane-" + lane)
    if not os.path.isdir(path):
        raise StallError("lane-%s is no directory under %s" %
                         (lane, lanes_dir))
    status, branch = review_verdict.git(path, "symbolic-ref", "--short",
                                        "-q", "HEAD")
    tip = review_verdict.resolve(path, "HEAD", "commit")
    running = ["a live run on lane %s" % lane] if (
        os.path.realpath(path) in live) else []
    if status != 0 or tip is None:
        # No step branch is checked out: nothing there waits to land, but a
        # run on the lane is still a run.
        return {"lane": lane, "branch": None, "tip": None, "landed": False,
                "merge": False, "moving": running}
    landed = on_main(repo, tip, main_ref)
    merge = (not landed and has_merge_verdict(
        records, review_verdict.resolve(path, tip, "tree")))
    moving = running
    if before is not None and before.get("tip") not in (None, tip):
        moving.append("a new commit on %s (lane %s)" % (branch, lane))
    if (before is not None and before.get("tip") and
            not before.get("landed") and
            on_main(repo, before["tip"], main_ref)):
        moving.append("%s landed since the last check (lane %s)" %
                      (branch, lane))
    return {"lane": lane, "branch": branch, "tip": tip, "landed": landed,
            "merge": merge, "moving": moving}


def classify(readings, before):
    """(state, note, stalled count) of one foreman from its lanes' readings
    and its count at the previous check."""
    moving = [reason for r in readings for reason in r["moving"]]
    waiting = [r for r in readings if r["merge"]]
    if moving:
        return MOVING, "moving: " + "; ".join(moving), 0
    if waiting:
        notes = ["%s (lane %s): MERGE recorded, tip %s not on main" %
                 (r["branch"], r["lane"], r["tip"][:SHORT])
                 for r in waiting]
        count = before.get("stalled_count", 0) + 1
        return STALLED, ("; ".join(notes) + "; no live run, no new commit "
                         "and no landing since the last check"), count
    return IDLE, "idle: no live run, no new commit, no landing; nothing " \
        "with a MERGE verdict waits to land", 0


def foreman_report(foreman, readings, before):
    mode = foreman.get("mode")
    if mode is not None:
        if mode not in EXEMPT_STATES:
            raise StallError("foreman %s has mode %r, one of %s" % (
                foreman["name"], mode, ", ".join(sorted(EXEMPT_STATES))))
        return {"name": foreman["name"], "state": EXEMPT_STATES[mode],
                "escalate": False, "stalled_count": 0,
                "note": "%s: exempt from the stall check" % mode}
    state, note, count = classify(readings, before)
    return {"name": foreman["name"], "state": state,
            "escalate": count >= ESCALATE_AFTER, "stalled_count": count,
            "note": note}


def check(roster, lanes_dir, repo, main_ref, records, snapshot_path, live,
          now=None):
    """One check: the report of every foreman of `roster`, and the snapshot
    the next check compares with, written after the report is whole (an
    error writes nothing)."""
    snapshot = read_snapshot(snapshot_path) or {}
    lanes_before = snapshot.get("lanes", {})
    foremen_before = snapshot.get("foremen", {})
    readings = {}
    for foreman in roster:
        if foreman.get("mode") is not None:
            continue
        for lane in foreman.get("lanes", []):
            if lane not in readings:
                readings[lane] = lane_reading(
                    lane, lanes_dir, repo, main_ref, records,
                    lanes_before.get(lane), live)
    report = {"checked_at": (now or datetime.datetime.now(
        datetime.timezone.utc)).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "foremen": []}
    for foreman in roster:
        mine = [readings[lane] for lane in foreman.get("lanes", [])
                if lane in readings]
        report["foremen"].append(foreman_report(
            foreman, mine, foremen_before.get(foreman["name"], {})))
    main_tip = review_verdict.resolve(repo, main_ref, "commit")
    if main_tip is None:
        raise StallError("%s is no commit of %s" % (main_ref, repo))
    premerge.write_json(snapshot_path, {
        "main": main_tip,
        "lanes": {lane: {"branch": r["branch"], "tip": r["tip"],
                         "landed": r["landed"]}
                  for lane, r in readings.items()},
        "foremen": {f["name"]: {"stalled_count": f["stalled_count"]}
                    for f in report["foremen"]}})
    return report


def read_roster(path):
    try:
        with open(path, encoding="utf-8") as f:
            roster = json.load(f)
    except (OSError, ValueError) as error:
        raise StallError("the roster %s cannot be read: %s" % (path, error))
    if not isinstance(roster, list) or not all(
            isinstance(f, dict) and f.get("name") for f in roster):
        raise StallError("the roster %s is not a list of foremen with a "
                         "name each" % path)
    return roster


def main(argv, stderr=sys.stderr):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--repo", required=True,
                        help="the main checkout, which lands are merged into")
    parser.add_argument("--lanes-dir", required=True)
    parser.add_argument("--records", required=True,
                        help="the dashboard directory (review/ is below it)")
    parser.add_argument("--snapshot", required=True)
    parser.add_argument("--roster", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--main-ref", default="main")
    parser.add_argument("--proc", default=PROC,
                        help="the process table to read (default /proc)")
    args = parser.parse_args(argv)
    try:
        roster = read_roster(args.roster)
        live = live_lanes(args.proc)
        report = check(roster, args.lanes_dir, args.repo, args.main_ref,
                       args.records, args.snapshot, live)
        premerge.write_json(args.out, report)
    except StallError as error:
        print("liveness_stall: %s" % error, file=stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
