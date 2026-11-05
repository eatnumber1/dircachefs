#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Which foremen are stalled (tools/agents/README.md, "liveness_stall").

    python3 -I tools/agents/liveness_stall.py --repo MAIN --lanes-dir DIR \\
        --records DASHBOARD_DIR --snapshot FILE --roster FILE --out FILE \\
        [--main-ref main]

A foreman is stalled when a step of its lanes has a MERGE-class verdict (the
deciding reviewer's, and every role's latest round passing: review_verdict)
whose tip is not on main, and nothing shows it moving: no live foreman run on
its lane, no new commit on the branch and no landing of it since the previous
check's snapshot. The word moving is written only for one of those three; a
foreman with none is idle, and an idle foreman with a MERGE step unlanded is
stalled. Escalation counts checks, not time: stalled at two consecutive
checks sets `escalate`, which Main hears of through the liveness collector of
dashboard.py.

Every word of a report comes from evidence read now (git, the verdict
records, the process list) and from the previous snapshot; nothing is
carried over from an earlier liveness.json, whose notes are claims, not
evidence. The roster names each foreman and its lanes, and says whether a
foreman is interactive (russ's own session: exempt), paused or retired.
"""

import argparse
import datetime
import json
import os
import re
import subprocess
import sys

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import premerge  # noqa: E402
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
# The `--lane N` (or `--lane=N`) of a foreman.py command line. `--lane-sandbox`
# is another flag.
LANE_FLAG = re.compile(r"--lane(?:=|\s+)([\w.]+)")
FOREMAN_COMMAND = re.compile(r"(?<![\w.-])foreman(?:\.py)?(?=\s)")
SHORT = 9


class StallError(Exception):
    """A reading is no answer; the message is why
    (docs/rules/process/fail-no-answer.md)."""


def live_lanes(ps_text):
    """The lanes a running foreman.py names in `ps -eo args` output."""
    lanes = set()
    for line in ps_text.splitlines():
        if not FOREMAN_COMMAND.search(line):
            continue
        lanes.update(LANE_FLAG.findall(line))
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
    if status != 0 or tip is None:
        # No step branch is checked out: nothing there waits to land.
        return {"lane": lane, "branch": None, "tip": None, "landed": False,
                "merge": False, "moving": [], "live": lane in live}
    landed = on_main(repo, tip, main_ref)
    merge = (not landed and has_merge_verdict(
        records, review_verdict.resolve(path, tip, "tree")))
    moving = []
    if lane in live:
        moving.append("a live run on lane %s" % lane)
    if before is not None and before.get("tip") not in (None, tip):
        moving.append("a new commit on %s (lane %s)" % (branch, lane))
    if (before is not None and before.get("tip") and
            not before.get("landed") and
            on_main(repo, before["tip"], main_ref)):
        moving.append("%s landed since the last check (lane %s)" %
                      (branch, lane))
    return {"lane": lane, "branch": branch, "tip": tip, "landed": landed,
            "merge": merge, "moving": moving, "live": lane in live}


def classify(foreman, readings, before):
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
    state, note, count = classify(foreman, readings, before)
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


def process_list():
    done = subprocess.run(["ps", "-eo", "args"], capture_output=True,
                          text=True, check=False)
    if done.returncode != 0:
        raise StallError("ps failed: %s" % done.stderr.strip())
    return done.stdout


def main(argv, ps_text=None, stderr=sys.stderr):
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
    args = parser.parse_args(argv)
    try:
        roster = read_roster(args.roster)
        live = live_lanes(process_list() if ps_text is None else ps_text)
        report = check(roster, args.lanes_dir, args.repo, args.main_ref,
                       args.records, args.snapshot, live)
        premerge.write_json(args.out, report)
    except StallError as error:
        print("liveness_stall: %s" % error, file=stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
