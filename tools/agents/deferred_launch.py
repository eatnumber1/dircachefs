#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Launches that foreman.py deferred instead of refusing (F750 follow-up).

A capacity refusal (admission, the Workers AI day, the DeepSeek balance, the
Go meter) is not a "no": the job is fine, the pool is full. foreman.py exits
4 and leaves a record here: the argv to run again, the model_chain entries
the job needs, the launcher's notify command and why it waits. There is no
expiry. A record ends on an event only: the job starts, an entry leaves the
model chains, or `cancel ID`.

  deferred_launch.py [--dir DIR] list
  deferred_launch.py [--dir DIR] cancel ID
  deferred_launch.py [--dir DIR] sweep

`sweep` is run by the dashboard refresh (a timer; a foreman run's end does
not run it yet). It walks the records oldest first and, per pool (provider),
starts at most one: the job's foreman.py argv again with `--detach` and
`--deferred-id ID`, in the launcher's DCFS_DISPATCHER* environment, so that
foreman.py itself removes the record when it passes every check and rewrites
the reason when it is refused again. A record just tried is left alone for
CLAIM_SECONDS, the time its admission may take.
"""

import argparse
import json
import os
import subprocess
import sys
import tempfile
import time

DEFAULT_DIR = "~/.cache/dcfs/deferred-launches"
EXIT_DEFERRED = 4
# A record a sweep has just started is not started again for this long: the
# run's admission may take up to foreman.EXTERNAL_TIMEOUT_S (90 s) to answer.
CLAIM_SECONDS = 120
# The environment of the launcher that a re-run needs, so that its end wakes
# the launcher and not the sweep's own unit.
LAUNCHER_ENV = ("DCFS_DISPATCHER_STATE", "DCFS_DISPATCHER")


def directory(path):
    return os.path.expanduser(path or DEFAULT_DIR)


def record_path(dir_, ident):
    return os.path.join(dir_, ident + ".json")


def write(dir_, rec):
    """Writes `rec` whole: a reader never sees half a record."""
    os.makedirs(dir_, exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=dir_, prefix=".tmp-")
    with os.fdopen(fd, "w", encoding="utf-8") as f:
        json.dump(rec, f, sort_keys=True)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, record_path(dir_, rec["id"]))


def providers_of(entries):
    return sorted({e.split("/", 1)[0] for e in entries})


def defer(dir_, argv, cwd, entries, reason, notify, now, not_before=None,
          environ=None):
    """Records a deferred launch and returns its id. `environ` is the
    launcher's: its LAUNCHER_ENV is kept for the re-run."""
    ident = "dl-%d-%s" % (now, os.urandom(3).hex())
    write(dir_, {
        "id": ident, "argv": list(argv), "cwd": cwd,
        "entries": list(entries), "pools": providers_of(entries),
        "reason": reason, "since": now, "not_before": not_before,
        "notify": list(notify or []),
        "env": {k: v for k, v in (environ or {}).items()
                if k in LAUNCHER_ENV}})
    return ident


def load(dir_):
    """The records, oldest first. A file that is not a record is skipped."""
    records = []
    try:
        names = sorted(os.listdir(dir_))
    except OSError:
        return records
    for name in names:
        if not name.endswith(".json") or name.startswith("."):
            continue
        try:
            with open(os.path.join(dir_, name), encoding="utf-8") as f:
                rec = json.load(f)
            rec["id"], rec["argv"], rec["since"]
        except (OSError, ValueError, KeyError, TypeError):
            continue
        records.append(rec)
    return sorted(records, key=lambda r: (r["since"], r["id"]))


def remove(dir_, ident):
    """Whether record `ident` existed."""
    try:
        os.unlink(record_path(dir_, ident))
    except FileNotFoundError:
        return False
    return True


def update_reason(dir_, ident, reason, now):
    """Whether record `ident` existed (and now says `reason`)."""
    for rec in load(dir_):
        if rec["id"] == ident:
            rec["reason"] = reason
            rec["checked"] = now
            write(dir_, rec)
            return True
    return False


def sweep(dir_, now, entry_gone, start, tell):
    """Walks the records oldest first and returns [(id, what)].

    `entry_gone(entry)` is true when the entry is on no model chain: the
    record ends and its launcher is told. `start(rec)` runs the job again.
    A record waits for its `not_before`, and for the next sweep when a
    record before it started on one of its pools in this one."""
    done = []
    started = set()
    for rec in load(dir_):
        gone = [e for e in rec.get("entries", ()) if entry_gone(e)]
        if gone:
            remove(dir_, rec["id"])
            tell(rec, "deferred launch %s ended: %s is on no model chain"
                 % (rec["id"], ", ".join(gone)))
            done.append((rec["id"], "ended"))
            continue
        if rec.get("not_before") and now < rec["not_before"]:
            done.append((rec["id"], "not yet"))
            continue
        if now - rec.get("tried_at", -CLAIM_SECONDS) < CLAIM_SECONDS:
            done.append((rec["id"], "claimed"))
            started |= set(rec.get("pools", ()))
            continue
        pools = set(rec.get("pools", ()))
        if pools & started:
            done.append((rec["id"], "waits"))
            continue
        started |= pools
        # Claim the record before the run: a second sweep inside its
        # admission window must not start it twice.
        rec["tried_at"] = now
        write(dir_, rec)
        start(rec)
        done.append((rec["id"], "tried"))
    return done


def tell_launcher(rec, message, runner=subprocess.run):
    """Tells the launcher through the record's notify command."""
    if rec.get("notify"):
        runner(list(rec["notify"]) + [message], capture_output=True,
               text=True, timeout=90, check=False)


def start_again(rec, popen=subprocess.Popen, environ=None):
    """foreman.py again for the deferred job: `--detach`, so that it has its
    run.log and run.pid, in the launcher's environment."""
    env = dict(os.environ if environ is None else environ)
    env.update(rec.get("env") or {})
    popen(list(rec["argv"]) + ["--detach", "--deferred-id", rec["id"]],
          cwd=rec.get("cwd") or None, env=env, stdin=subprocess.DEVNULL,
          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def chain_entry_gone(chains_path=None, environ=None):
    """A function: whether an entry is on no role's list of the chains. The
    chains carry `#effort` variants (max/claude-haiku-5-5#low) that a run's
    entry does not, so entries are compared without them."""
    import model_chain
    environ = os.environ if environ is None else environ
    chains = model_chain.load_chains(
        model_chain.chains_path(chains_path, environ), environ)
    listed = set()
    for role in chains.roles.values():
        listed.update(e.split("#", 1)[0] for e in role.models)
        listed.update(e.split("#", 1)[0] for e in role.non_deciding)

    def gone(entry):
        return entry.split("#", 1)[0] not in listed
    return gone


def main(argv=None, out=sys.stdout, err=sys.stderr, clock=time.time,
         tell=None, start=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--dir", default=None)
    parser.add_argument("--chains", default=None)
    sub = parser.add_subparsers(dest="cmd", required=True)
    sub.add_parser("list")
    sub.add_parser("sweep")
    cancel = sub.add_parser("cancel")
    cancel.add_argument("id")
    args = parser.parse_args(argv)
    dir_ = directory(args.dir)
    if args.cmd == "list":
        for rec in load(dir_):
            print("%s\t%s\t%s" % (rec["id"], ",".join(rec.get("entries", ())),
                                  rec.get("reason", "")), file=out)
        return 0
    if args.cmd == "cancel":
        for rec in load(dir_):
            if rec["id"] == args.id:
                remove(dir_, args.id)
                (tell or tell_launcher)(
                    rec, "deferred launch %s cancelled" % args.id)
                return 0
        print("no deferred launch %s" % args.id, file=err)
        return 1
    for ident, what in sweep(dir_, clock(), chain_entry_gone(args.chains),
                             start or start_again, tell or tell_launcher):
        print("%s\t%s" % (ident, what), file=out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
