#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Launches that foreman.py deferred instead of refusing (F750 follow-up).

A capacity refusal of foreman's own (the quota windows of Gemini, Claude,
agy, Go and Plus, the Go cap and reserve, the Workers AI day, the OpenRouter
balance and day, the DeepSeek balance) is not a "no": the job is fine, the
pool is full. A check that gives no answer (a meter that cannot be read, a
price over the cap, a brief) is a "no" and stays foreman's exit 2. foreman.py
exits 4 and leaves a record here. Admission's refusal leaves none: the job
waits in admission's waiting set (admission.py `check --join-set`), and
only a sweep's re-run of a record rewrites that record's reason. A record
holds the argv to run again, the model_chain
entries the job needs, the launcher's notify command and why it waits. There
is no expiry. A record ends on an event only: the job starts, an entry the
chains listed when it was deferred leaves them, `cancel ID`, or its re-run
is refused for good, crashes or cannot start.

  deferred_launch.py [--dir DIR] list
  deferred_launch.py [--dir DIR] cancel ID
  deferred_launch.py [--dir DIR] sweep

`sweep` is run by `dashboard_lanes.py sweep-deferred` (the refresh unit's
ExecStartPost) and at a foreman run's end (foreman.sweep_at_run_end), so two
sweeps can overlap: sweep holds the folder's lock (LOCK) over the idle
telling and the record walk, not admission's waiting-set starter. It walks
the records oldest first and,
per quota bucket (the pools admission charges the entry to, F974), starts at
most one: the job's
foreman.py argv again with `--detach` and `--deferred-id ID`, in the
launcher's DCFS_DISPATCHER* environment, so that foreman.py itself removes the
record when it passes every check and rewrites the reason when it is refused
again. A record just tried is left alone for
CLAIM_SECONDS, which covers the usual wait of its run for admission and is
no bound on it (the comment at CLAIM_SECONDS): a run that waits longer may
be started again. The job still starts once (formal/deferred_record.tla):
the run that removes the record starts it, and the folder's lock (LOCK),
held from a record's load to its write, lets no claim or reason be written
over a record removed meanwhile.

The sweep is also the starter of admission's waiting set (F1100,
start_admitted): before the records, it runs admission's decide and starts
each launch the decision reserved, as foreman.py with `--detach` and
`--reservation-id KEY`, and waits for that foreman to exit. main runs
admit_waiting (start_admitted waits for each foreman it starts), then reads
the ledger, then calls sweep, which takes LOCK: the starter works on
admission's ledger and touches no record, and the ledger read must follow
the starter's decision, which writes it.

Before it tries the records, the sweep tells of idle pools (F971,
idle_pools): a free pool, or a perishable one in its last ramp, that
refused work waits for while no job holds it.
"""

import argparse
import contextlib
import datetime
import fcntl
import json
import os
import subprocess
import sys
import tempfile
import time

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import admission_reservations  # noqa: E402
import model_chain  # noqa: E402
import priority_class  # noqa: E402

DEFAULT_DIR = "~/.cache/dcfs/deferred-launches"
EXIT_DEFERRED = 4
# A record a sweep has just started is not started again for this long: the
# usual wait of its run for admission and the meters. It bounds nothing
# (F1305: a call into admission has no bound), so a run that waits longer
# may be started a second time. The job still starts once
# (formal/deferred_record.tla): the run that removes the record starts it,
# a run that finds it gone is refused as cancelled, and under the folder's
# lock (LOCK) no claim or reason is written over a record removed since
# its load. A run that is refused again clears the claim (update_reason).
CLAIM_SECONDS = 600
# The idle episodes already told of, by record (idle_pools).
IDLE_TOLD = ".idle-told.json"
# The lock sweep holds over the idle telling and the record walk, the record
# writers over their load and write (remove, update_reason) and cancel over
# its load, removal and tell: a record's load, claim (`tried_at`) and start
# must not interleave with another sweep's, or the job runs twice, a claim
# is lost, two sweeps tell of one idle episode, or a rewrite replaces a
# record a sweep has loaded or puts back one that has ended. main takes it
# after admit_waiting and the ledger read, which touch no record. A holder
# never takes it again, so the inner writers (_remove, _update_reason)
# assume it is held.
LOCK = ".sweep.lock"
# The environment of the launcher that a re-run needs, so that its end wakes
# the launcher and not the sweep's own unit.
LAUNCHER_ENV = ("DCFS_DISPATCHER_STATE", "DCFS_DISPATCHER",
                "DCFS_COORDINATOR", "DCFS_WORK_CLAIMS", "DCFS_TURN_RESERVATION",
                "CLAUDE_CONFIG_DIR")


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


def _admission():
    """admission.py, which imports this module: imported when first used."""
    import admission  # noqa: PLC0415
    return admission


def buckets_of(entries, pools):
    """The quota buckets a launch of `entries` takes a turn of (F974, Main
    451): the names of the pools admission charges each entry to
    (admission.pools_of over the `pools` tables), so that co-drawn pools
    block together and agy's Gemini and Claude/GPT pools do not; an entry
    no pool charges keeps its provider's turn, as before."""
    keys = set()
    for entry in entries:
        keys.update([pool["name"] for pool in _admission().pools_of(
            entry, pools)] or [entry.split("/", 1)[0]])
    return keys


def record_buckets(rec, pools):
    """`rec`'s buckets: buckets_of its entries, or with no pools tables
    (or no entries) its providers."""
    if pools is None or not rec.get("entries"):
        return set(rec.get("pools") or providers_of(rec.get("entries", ())))
    return buckets_of(rec["entries"], pools)


def bucket_state(keys, pools, history, ledger, now):
    """What admission reads of the buckets `keys` at `now` (seconds), which
    a refused launch is retried on: each pool's table, its latest reading
    up to `now` (the use and the reset, whether the reset has passed and
    whether the reading is fresh; when it was read only while a charge to
    the pool has completed) and the reservations charged to it, with
    whether each one's window has ended. None when a key is no pool (a
    provider's turn) or the ledger's reservations are no object: unknown
    is no evidence that nothing changed."""
    instant = admission_reservations.instant
    at = datetime.datetime.fromtimestamp(now, datetime.timezone.utc)
    tables = {pool.get("name"): pool for pool in pools}
    held = ledger.get("reservations", {}) if isinstance(ledger, dict) else None
    if not isinstance(held, dict):
        return None

    def before(value):
        """Whether the time `value` is at or before `at`; None if it is no
        time."""
        try:
            return instant(value) <= at
        except (TypeError, ValueError, AttributeError):
            return None

    state = {}
    for key in sorted(keys):
        if key not in tables:
            return None
        rows = []
        for row in history:
            try:
                when = instant(row["when"])
            except (TypeError, ValueError, KeyError, AttributeError):
                continue
            if row.get("pool") == key and when <= at:
                rows.append((when, row))
        charges = sorted(
            [ident, charge.get("points"), charge.get("window_end"),
             entry.get("completed_at"), before(charge.get("window_end"))]
            for ident, entry in held.items() if isinstance(entry, dict)
            and isinstance(entry.get("charges"), dict)
            for name, charge in entry["charges"].items()
            if name == key and isinstance(charge, dict))
        state[key] = {"pool": tables[key], "reading": None, "held": charges}
        if rows:
            when, latest = max(rows, key=lambda item: item[0])
            # Admission reads a reading a day old as none (admission.STALE).
            state[key]["reading"] = [
                latest.get("used_pct"), latest.get("resets"),
                before(latest.get("resets")),
                at - when <= _admission().STALE]
            # A newer reading may release a completed charge
            # (admission_reservations.Ledger.reconcile): its time counts.
            if any(charge[3] is not None for charge in charges):
                state[key]["read_at"] = latest.get("when")
    return json.loads(json.dumps(state, sort_keys=True, default=str))


def entry_sources(entries, environ=None, entry_gone=None, err=None):
    """The current source of each entry, or None if chains cannot be read."""
    try:
        gone = entry_gone or chain_entry_gone(None, environ)
        return {e: "explicit" if gone(e) else "chain" for e in entries}
    except model_chain.ChainError as e:
        print("deferred_launch: no entry sources: %s" % e,
              file=err or sys.stderr)
        return None


def defer(dir_, argv, cwd, entries, reason, notify, now, not_before=None,
          environ=None, entry_gone=None, err=None, step=None, parent=None):
    """Records a deferred launch and returns its id.

    `step` and `parent` are the run's labels (foreman's positional step and
    --parent), kept so that a record is ranked by the work claims that
    reach its run (admission_policy.blocked_launches, F1001): the step is
    a positional of the argv, which only foreman's parser can find there.

    `environ` is the launcher's: its LAUNCHER_ENV is kept for the re-run.
    It takes no lock: the record is written whole under an id no other
    actor can know, so there is nothing to interleave with a sweep's.
    Each entry's source is kept too: "chain" when a role's chain lists it
    now (`entry_gone`, default chain_entry_gone of the launcher's chain
    file), else "explicit" (a screen's Cloudflare or :free model). Only a
    chain entry ends its record by leaving the chains (Main msg 615). A
    chain file that cannot be read is said on `err` (default stderr) and
    keeps no sources, and the sweep treats every entry as a chain entry.
    """
    ident = "dl-%d-%s" % (now, os.urandom(3).hex())
    record = launch_object(argv, cwd, entries, notify, environ=environ,
                           entry_gone=entry_gone, err=err, step=step,
                           parent=parent)
    record.update({
        "id": ident, "entries": list(entries),
        "pools": providers_of(entries), "reason": reason, "since": now,
        "not_before": not_before})
    write(dir_, record)
    return ident


def launch_object(argv, cwd, entries, notify, environ=None, entry_gone=None,
                  err=None, step=None, parent=None):
    """Return the fields that start a launch with no record to read.

    They are a record's fields less its id, reason, entries, pools and
    times (admission_reservations.check_launch checks them). defer's
    docstring says what `step`, `parent`, `environ` and each entry's
    source are kept for."""
    sources = entry_sources(entries, environ, entry_gone, err)
    return {"argv": list(argv), "cwd": cwd, "notify": list(notify or []),
            "sources": sources, "step": step, "parent": parent,
            "env": {k: v for k, v in (environ or {}).items()
                    if k in LAUNCHER_ENV}}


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


def _remove(dir_, ident):
    """Whether record `ident` existed; the folder's lock (LOCK) is held."""
    try:
        os.unlink(record_path(dir_, ident))
    except FileNotFoundError:
        return False
    return True


def remove(dir_, ident):
    """Whether record `ident` existed.

    The folder's lock (LOCK) is held over the removal: a sweep's load and
    claim of the record must not interleave with it, or the claim's write
    would put the record back."""
    with _folder_lock(dir_):
        return _remove(dir_, ident)


def _update_reason(dir_, ident, reason, now, entries=None, environ=None):
    """update_reason's load and write; the folder's lock (LOCK) is held."""
    for rec in load(dir_):
        if rec["id"] == ident:
            if entries is not None:
                old_entries = rec.get("entries", [])
                old_sources = rec.get("sources")
                added = [e for e in entries if e not in old_entries]
                if old_entries != list(entries):
                    rec.pop("tried_state", None)
                rec["entries"] = list(entries)
                rec["pools"] = providers_of(entries)
                if added or isinstance(old_sources, dict):
                    sources = entry_sources(added, environ) if added else {}
                    rec["sources"] = {}
                    for entry in entries:
                        origin = (old_sources if entry in old_entries
                                  else sources)
                        rec["sources"][entry] = (origin or {}).get(
                            entry, "chain")
            rec["reason"] = reason
            rec["checked"] = now
            rec.pop("tried_at", None)
            write(dir_, rec)
            return True
    return False


def update_reason(dir_, ident, reason, now, entries=None, environ=None):
    """Whether record `ident` existed; refresh its reason and resolved demand.

    The folder's lock (LOCK) is held over the load and the write: the write
    must not replace a record a sweep or cancel has loaded, or put one back
    that they have ended.

    A re-picked role may draw different pools. Its previous tried_state
    describes the old demand and must not suppress the new pick's turn.
    entries=None leaves demand unchanged. environ=None uses entry_sources'
    default environment when classifying newly added entries.
    """
    with _folder_lock(dir_):
        return _update_reason(dir_, ident, reason, now, entries=entries,
                              environ=environ)


def model_less_role(rec):
    """Whether the saved launch asks foreman to re-pick its worker role."""
    argv = rec["argv"]
    values = model_chain.flag_values
    return (bool(values(argv, ("--role",)))
            and not values(argv, ("--model",)))


def required_entries(rec, entries):
    """Entries that must remain on a chain before retrying a saved launch."""
    if not model_less_role(rec):
        return entries
    # A model-less role re-picks its worker and the default reviewer.
    # An explicit reviewer, even one matching the worker, stays pinned,
    # as does the Claude review backend's fixed max/haiku default.
    reviews = entries[1:]
    explicit_review = model_chain.flag_values(rec["argv"], ("--review-model",))
    review_backend = (model_chain.flag_values(
        rec["argv"], ("--review-backend",)) or [None])[-1]
    return (reviews if explicit_review or review_backend == "claude"
            or list(reviews) != list(entries[:1]) else ())


def launcher_class(rec):
    """The class (priority_class) a launch runs as: that of the coordinator
    named by the record's DCFS_COORDINATOR (the one its turn inherited), or
    of the one whose session file DCFS_DISPATCHER_STATE names. 3 without
    either."""
    env = rec.get("env") or {}
    try:
        table = priority_class.read_classes(priority_class.DEFAULT_CLASSES)
    except (OSError, ValueError):
        return priority_class.UNKNOWN_CLASS
    if env.get("DCFS_COORDINATOR"):
        return priority_class.class_of(env["DCFS_COORDINATOR"], table)
    if env.get("DCFS_DISPATCHER_STATE"):
        return priority_class.state_class(env["DCFS_DISPATCHER_STATE"])
    return priority_class.UNKNOWN_CLASS


@contextlib.contextmanager
def _folder_lock(dir_):
    """Holds the folder's LOCK exclusively.

    A deleted folder is not made again: nothing is locked then."""
    try:
        lock = open(os.path.join(dir_, LOCK), "a", encoding="utf-8")
    except FileNotFoundError:
        yield
        return
    with lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        yield


def sweep(dir_, now, entry_gone, start, tell, pools, state, running=(),
          err=None, to_main=None):
    """Tells of the idle pools and walks the records.

    The folder's lock (LOCK) is held over both: two overlapping sweeps (the
    refresh unit and a run's end) must not both tell of one idle episode or
    start a record twice. Returns the lines: "ID\tidle POOL" for each idle
    pool told (idle_pools), then "ID\twhat" for each record (_sweep)."""
    with _folder_lock(dir_):
        lines = ["%s\tidle %s" % (ident, name)
                 for ident, name, _ in idle_pools(dir_, now, pools, state,
                                                  tell, running, err=err,
                                                  to_main=to_main)]
        lines += ["%s\t%s" % (ident, what)
                  for ident, what in _sweep(dir_, now, entry_gone, start,
                                            tell, pools, state)]
        return lines


def _sweep(dir_, now, entry_gone, start, tell, pools=None, state=None):
    """Walks the records by class, then oldest first, and returns [(id, what)]:
    a class 1 launch takes its bucket's turn before an older one of class 3
    (Main, 2026-11-09, msg 265), with no aging (priority_class).

    `entry_gone(entry)` is true when the entry is on no model chain: the
    record of a chain entry (defer's sources) ends and its launcher is
    told. `start(rec)` runs the job again.
    A record waits for its `not_before`, and for the next sweep when a
    record before it started on one of its buckets in this one: the pools
    admission charges its entries to, of the `pools` tables
    (record_buckets; without them, its providers).
    `state(buckets, now)` is bucket_state's view of admission's inputs.
    A record refused since its last try with that view unchanged
    (Main 451: one such head was tried 24 times in a row) gives up its
    turn: it is tried after the others ("unchanged" if one of them took
    the turn), and still tried when none did, since a paced pool's line
    moves with time alone (admission.budget_refusal). Such records are
    tried by class, then the one refused longest ago first (its
    `checked`), so that each has its turn in rotation within its class."""
    done = []
    started = set()
    later = []
    for rec in sorted(load(dir_), key=lambda r: (
            launcher_class(r), r["since"], r["id"])):
        sources = rec.get("sources") or {}
        entries = rec.get("entries", ())
        required = required_entries(rec, entries)
        gone = [e for e in required
                if sources.get(e, "chain") == "chain" and entry_gone(e)]
        if gone:
            _remove(dir_, rec["id"])
            tell(rec, "deferred launch %s ended: %s is on no model chain"
                 % (rec["id"], ", ".join(gone)))
            done.append((rec["id"], "ended"))
            continue
        if rec.get("not_before") and now < rec["not_before"]:
            done.append((rec["id"], "not yet"))
            continue
        buckets = record_buckets(rec, pools)
        if now - rec.get("tried_at", -CLAIM_SECONDS) < CLAIM_SECONDS:
            done.append((rec["id"], "claimed"))
            started |= buckets
            continue
        view = state(buckets, now) if state else None
        if ("tried_at" not in rec and view is not None
                and rec.get("tried_state") == view):
            later.append((rec, buckets, view))
            continue
        done.append(_try(dir_, rec, buckets, view, now, started, start, tell))
    later.sort(key=lambda item: (launcher_class(item[0]),
                                 item[0].get("checked", 0), item[0]["since"],
                                 item[0]["id"]))
    for rec, buckets, view in later:
        done.append(_try(dir_, rec, buckets, view, now, started, start, tell,
                         busy="unchanged"))
    return done


def _try(dir_, rec, buckets, view, now, started, start, tell, busy="waits"):
    """Starts `rec` unless one of its `buckets` was `started` in this sweep
    (then (id, `busy`)); returns (id, what)."""
    if buckets & started:
        return rec["id"], busy
    started |= buckets
    # Claim the record before the run, for the usual wait of the run (the
    # comment at CLAIM_SECONDS). The view it is tried on is kept, so that
    # a refusal (update_reason) can be told from a changed bucket.
    rec["tried_at"] = now
    rec["tried_state"] = view
    write(dir_, rec)
    try:
        start(rec)
    except OSError as e:
        # A lane freed meanwhile, a script gone: the launch cannot run.
        _remove(dir_, rec["id"])
        tell(rec, "deferred launch %s ended: it cannot start (%s)"
             % (rec["id"], e))
        return rec["id"], "failed"
    return rec["id"], "tried"


def idle_episode(view, now, freed=None):
    """The idle episode of a pool, from bucket_state's `view` of it at
    `now` (seconds), or None when it is not idle (F971, Main 513-515):
    a reservation still open on it holds it, and a reading at 100% before
    its reset spends it. A free pool (a zero window: Yubaba, NVIDIA,
    Cloudflare) is idle from its renewal or a landing; its episode is its
    latest reset and `freed`, the last sweep that saw fewer jobs on it
    than the sweep before, so a renewal or that fall starts another (a
    job that starts and ends between two sweeps, or ends as another
    starts, is not seen). A perishable one (MiniMax's windows) is idle
    only in its last `ramp_hours` before its reset, by a fresh reading:
    unknown use is no evidence of room."""
    pool, reading = view["pool"], view["reading"]
    if any(charge[3] is None and charge[4] is not True
           for charge in view["held"]):
        return None
    if (reading is not None and reading[2] is False
            and admission_reservations.points(reading[0])
            and reading[0] >= 100):
        return None
    if pool.get("window_seconds") == 0:
        renewal = reading[1] if reading and reading[2] is False else None
        return ("a free pool" + (", renewed to %s" % renewal
                                 if renewal else "")
                + (", free since a job ended by %d" % freed
                   if freed else ""))
    ramp = pool.get("ramp_hours")
    if (not admission_reservations.points(ramp) or not ramp
            or reading is None or reading[2] is not False
            or not reading[3]):
        return None
    try:
        reset = admission_reservations.instant(reading[1])
    except (TypeError, ValueError, AttributeError):
        return None
    left = (reset - datetime.datetime.fromtimestamp(
        now, datetime.timezone.utc)).total_seconds()
    if left > ramp * 3600:
        return None
    return "in its ramp, the last %g hours before its reset at %s" % (
        ramp, reading[1])


def idle_pools(dir_, now, pools, state, tell, running=(), err=None,
               to_main=None):
    """Tells of the idle pools that refused records wait for (F971; russ's
    gap at 15:4x PST, 2026-11-15) and returns [(id, pool, message)]. A
    record waits when its `not_before` has passed, no sweep is trying it
    and its last run was refused (`checked`): one never tried yet is the
    sweep's to try. A pool is busy when the `running` jobs
    (admitted_running: admission charges a zero window nothing)
    fill it (admission.concurrency_refusal); the sweep keeps how many draw
    each pool, and when that count falls, for idle_episode. For the
    first of its buckets (record_buckets) that idle_episode finds idle,
    its launcher is told through `tell`, once
    per record and episode; a record with no notify command has no
    owner, and its message is for Main (Main 514, 526): `to_main(message)`
    queues it in Main's inbox and says whether it was queued, and only a
    message that was not (or no `to_main`) is said on `err` when given
    (F972). The [pool, episode]
    pairs told are kept in IDLE_TOLD, for the records that still wait."""
    path = os.path.join(dir_, IDLE_TOLD)
    try:
        with open(path, encoding="utf-8") as f:
            memory = json.load(f)
    except (OSError, ValueError):
        memory = {}
    if not isinstance(memory, dict):
        memory = {}
    told = memory.get("told") if isinstance(memory.get("told"), dict) else {}
    freed = (memory.get("freed") if isinstance(memory.get("freed"), dict)
             else {})
    jobs = {}
    for entries in running:
        for name in buckets_of(entries, pools):
            jobs[name] = jobs.get(name, 0) + 1
    before = memory.get("jobs") if isinstance(memory.get("jobs"), dict) else {}
    freed.update({name: now for name, count in before.items()
                  if isinstance(name, str) and isinstance(count, int)
                  and count > jobs.get(name, 0)})
    drawn = set(jobs)
    tables = {pool.get("name"): pool for pool in pools}
    busy = {name for name in drawn if name in tables
            and _admission().concurrency_refusal(tables[name], running)}
    records = load(dir_)
    kept = {rec["id"]: told[rec["id"]] for rec in records
            if rec["id"] in told}
    result = []
    for rec in records:
        if ((rec.get("not_before") and now < rec["not_before"])
                or now - rec.get("tried_at", -CLAIM_SECONDS) < CLAIM_SECONDS
                or "checked" not in rec):
            continue
        for name in sorted(record_buckets(rec, pools)):
            view = state({name}, now) if state and name not in busy else None
            episode = (idle_episode(view[name], now, freed.get(name))
                       if view else None)
            if episode is None:
                continue
            if [name, episode] in kept.get(rec["id"], []):
                break  # Its owner knows the work could run there.
            message = ("pool %s is idle (%s) while deferred launch %s (%s) "
                       "waits: %s" % (name, episode, rec["id"],
                                      ", ".join(rec.get("entries", ())),
                                      rec.get("reason", "")))
            if rec.get("notify"):
                tell(rec, message)
            else:
                queued = to_main is not None and to_main(message)
                if not queued and err is not None:
                    print("deferred_launch: for Main, no owner known: "
                          + message, file=err)
            kept.setdefault(rec["id"], []).append([name, episode])
            result.append((rec["id"], name, message))
            break
    if kept or freed or jobs or memory:
        os.makedirs(dir_, exist_ok=True)
        fd, tmp = tempfile.mkstemp(dir=dir_, prefix=".tmp-")
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            json.dump({"told": kept, "freed": freed, "jobs": jobs}, f,
                      sort_keys=True)
        os.replace(tmp, path)
    return result


def tell_launcher(rec, message, runner=subprocess.Popen):
    """Tells the launcher through the record's notify command, started
    detached and not waited for, as start_again starts a run: its result
    was never read, and the sweep has other records to try."""
    if rec.get("notify"):
        runner(list(rec["notify"]) + [message], stdin=subprocess.DEVNULL,
               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
               start_new_session=True)


def tell_main(message, runner=subprocess.run):
    """Queues `message` in Main's inbox through tell.py (F972) and says
    whether it was queued. tell.py returns once the message is in the inbox
    (Main 657); the drainer it may start is detached, and its stdio is
    closed, so nothing here waits on the send."""
    script = os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "tell.py")
    try:
        done = runner(
            [sys.executable, "-I", script, "--from", "deferred sweep",
             "Main", message],
            stdin=subprocess.DEVNULL, capture_output=True, text=True,
            check=False)
    except OSError:
        return False
    return done.returncode == 0


def start_detached(obj, args, environ, call, **kwargs):
    """Starts foreman.py from `obj`, as both starters do.

    `call` of the argv of `obj` (a deferred record or a launch object)
    and `args`, in its cwd, with no stdio, in `environ` without the
    launcher's own variables (LAUNCHER_ENV) and under its env.
    """
    saved_env = LAUNCHER_ENV + admission_reservations.ROUTING_ENV
    env = {k: v for k, v in environ.items() if k not in saved_env}
    env.update(obj.get("env") or {})
    head, rest = model_chain.head_and_rest(obj["argv"])
    return call(list(head) + list(args) + list(rest),
                cwd=obj.get("cwd") or None,
                env=env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL, **kwargs)


def start_again(rec, popen=subprocess.Popen, environ=None):
    """foreman.py again for the deferred job: `--detach`, so that it has its
    run.log and run.pid, in the launcher's environment."""
    start_detached(rec, ["--detach", "--deferred-id", rec["id"]],
                   os.environ if environ is None else environ, popen)


def start_admitted(admission_cmd, ledger_path, environ=None,
                   run=subprocess.run, err=sys.stderr, tell=tell_launcher):
    """Starts the launches admission's waiting set has room for (F1100).

    `admission_cmd decide` reserves the waiting entries that fit, with this
    process as their holder, and each reserved launch starts from the
    launch object its reservation keeps (launch_object) as foreman.py with
    `--detach --reservation-id KEY`. That foreman stamps itself as the
    reservation's holder (admission.py reservation-hold) before it starts
    its detached run, and the starter waits for it to exit
    (formal/admission_holder_release.tla, Variant "relay"). A start that
    fails, a refused hold included, or a launch's reservation that keeps
    none, is the start-failed event: it releases the reservation and
    decides again, and then its launcher is told whether it was released.
    A turn's reservation is left to its drainer. If the starter unwinds,
    the launches' reservations not yet started, or whose start failed, are
    released (reservation-failed), and a turn's, which its drainer may
    already be running on, is left; the one in flight and those started,
    whose runs may hold them, are left to the holder release. Returns
    (key, what happened) for each key a decision reserved; a decision
    with no answer is said on `err` and starts nothing.
    """
    environ = os.environ if environ is None else environ
    results = []
    queue = _decide(admission_cmd, [], run, err) or []
    # Each key's state, which one store changes, so an interrupt at any
    # line finds a key in the state before the store or after it.
    state = dict.fromkeys(queue, "queued")
    try:
        while queue:
            key = queue.pop(0)
            state[key] = "in flight"
            launch, why = _start_reserved(key, ledger_path, environ, run)
            if why is None:
                state[key] = "started"
                results.append(
                    (key, "started" if launch else "left to its drainer"))
                continue
            state[key] = "failed"
            results.append((key, "start failed: " + why))
            again = _decide(admission_cmd, [
                "--event", "start-failed", "--reservation-id", key], run, err)
            for other in again or []:
                state[other] = "queued"
            queue.extend(again or [])
            _tell_failed(tell, launch or {}, key, why, again is not None, err)
    except BaseException:
        # A start in flight or started is left to the holder release
        # (Ledger.release_dead): its foreman may have stamped itself and
        # started the detached run, which a process carrying the key keeps,
        # a run forked and not yet exec'd included
        # (formal/admission_holder_release.tla:Kill, Stamp and CarriesK).
        # The rest are released (_release, which leaves a turn's). A
        # failed key its start-failed decide released is in neither the
        # waiting set nor the reservations, so no decide reserved it
        # again, and Ledger.fail of a key gone changes nothing.
        _release(admission_cmd, ledger_path,
                 [key for key, now in state.items()
                  if now in ("queued", "failed")], run, err)
        raise
    return results


def _start_reserved(key, ledger_path, environ, run):
    """Starts the launch the reservation `key` keeps.

    Returns (launch, why): the launch it keeps and why its start failed,
    None once foreman.py has exited 0; (None, None) for a turn's.
    """
    try:
        entry = admission_reservations.read(ledger_path).body[
            "reservations"].get(key)
    except (OSError, ValueError) as e:
        return None, "admission's ledger cannot be read: %s" % e
    if entry is None:
        return None, "its reservation is gone"
    if admission_reservations.is_turn(entry):
        return None, None
    launch = entry.get("launch")
    if launch is None:
        return None, "no launch kept"
    try:
        done = start_detached(launch, ["--detach", "--reservation-id", key],
                              environ, run, check=False)
    except OSError as e:
        return launch, str(e)
    return launch, (None if done.returncode == 0
                    else "exit %d" % done.returncode)


def _tell_failed(tell, launch, key, why, released, err):
    """Tells the launcher of `launch` that entry `key` did not start.

    The message says whether its reservation was `released`; a notify
    command that cannot run is said on `err`.
    """
    message = "admission's entry %s did not start (%s); %s" % (
        key, why, "its reservation is released" if released else
        "admission's decide gave no answer, so its reservation may be held")
    try:
        tell(launch, message)
    except OSError as e:
        print("deferred_launch: the launcher of entry %s was not told: %s"
              % (key, e), file=err)


def _release(admission_cmd, ledger_path, keys, run, err):
    """Releases the launches' reservations in `keys` as the starter unwinds.

    A turn's, its drainer's, is left. Runs `admission_cmd
    reservation-failed` for the rest; a ledger that cannot be read, and a
    release that cannot run or fails, are said on `err`.
    """
    if not keys:
        return
    try:
        held = admission_reservations.read(ledger_path).body["reservations"]
    except (OSError, ValueError) as e:
        # Which key is a turn's is not known, so none is released; the
        # launches', held by the starter, are left to the holder release
        # once it has exited (Ledger.release_dead).
        print("deferred_launch: the reservations %s were not released: "
              "admission's ledger cannot be read: %s" % (", ".join(keys), e),
              file=err)
        return
    keys = [key for key in keys
            if not admission_reservations.is_turn(held.get(key) or {})]
    if not keys:
        return
    cmd = list(admission_cmd) + ["reservation-failed"]
    for key in keys:
        cmd += ["--reservation-id", key]
    try:
        done = run(cmd, stdin=subprocess.DEVNULL, capture_output=True,
                   text=True, check=False)
        why = None if done.returncode == 0 else (
            (done.stderr or "").strip() or "exit %d" % done.returncode)
    except OSError as e:
        # The run's one failure, as in _decide: admission.py cannot be
        # executed. Raised here, it would replace the exception being
        # unwound. Any other is a bug, raised with the unwound one as its
        # context.
        why = "%s: %s" % (type(e).__name__, e)
    if why:
        print("deferred_launch: the reservations %s were not released: %s"
              % (", ".join(keys), why), file=err)


def _decide(admission_cmd, event_args, run, err):
    """The keys `admission_cmd decide` reserved, or None for no answer.

    `event_args` is [] or the event's flags; no answer is said on `err`.
    """
    try:
        done = run(list(admission_cmd) + ["decide"] + event_args,
                   stdin=subprocess.DEVNULL, capture_output=True, text=True,
                   check=False)
    except OSError as e:
        print("deferred_launch: admission's decide gave no answer: %s" % e,
              file=err)
        return None
    if done.returncode != 0:
        print("deferred_launch: admission's decide gave no answer (exit "
              "%d): %s" % (done.returncode, (done.stderr or "").strip()),
              file=err)
        return None
    return [line[len("reserved: "):] for line in done.stdout.splitlines()
            if line.startswith("reserved: ")]


def admit_waiting(err):
    """start_admitted with admission.py itself and its own ledger."""
    admission = _admission()
    return start_admitted(
        [sys.executable, "-I", os.path.join(
            os.path.dirname(os.path.abspath(__file__)), "admission.py")],
        admission.expand(admission.DEFAULT_RESERVATIONS), err=err)


def chain_entry_gone(chains_path=None, environ=None):
    """A function: whether an entry is on no role's list of the chains. The
    chains carry `#effort` variants (max/NAME#low) that a run's
    entry does not, so entries are compared without them."""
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
         tell=None, start=None, proc_root="/proc", to_main=None,
         admit=None):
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
        # Hold the folder's lock (LOCK) across the load, the removal and
        # the tell: a sweep walking the same folder must not see a record
        # half-removed, or tell of one that a sweep already ended.
        with _folder_lock(dir_):
            for rec in load(dir_):
                if rec["id"] == args.id:
                    _remove(dir_, args.id)
                    (tell or tell_launcher)(
                        rec, "deferred launch %s cancelled" % args.id)
                    return 0
        print("no deferred launch %s" % args.id, file=err)
        return 1
    pools = admission_pools(err)
    if pools is None:
        return 1
    for key, what in (admit or admit_waiting)(err):
        print("%s\t%s" % (key, what), file=out)
    # Read after the starter's decision, which writes the ledger.
    state = sweep_state(pools, err)
    told = tell or tell_launcher
    running = admitted_running(proc_root)
    for line in sweep(dir_, clock(), chain_entry_gone(args.chains),
                      start or start_again, told, pools, state,
                      running=running, err=err, to_main=to_main or tell_main):
        print(line, file=out)
    return 0


def admission_pools(err):
    """The pools tables of admission's pools file (DCFS_POOLS), or None,
    said on `err`, when it cannot be read (admission.read_pools): then
    admission refuses every launch as no answer, and nothing may start
    (Hamming, F974: a start it refused was dropped by foreman)."""
    admission = _admission()
    try:
        return admission.read_pools(
            os.environ.get("DCFS_POOLS", admission.DEFAULT_POOLS))
    except admission.InputError as e:
        print("deferred_launch: cannot read admission's pools file, so "
              "nothing starts: %s" % e, file=err)
        return None


def sweep_state(pools, err):
    """The state for sweep, over the `pools` tables (admission_pools).

    It is read from admission's pools history and its reservation ledger.
    Without either there is no state (None), and every record is tried in
    its turn; the gap is said on `err`.
    """
    admission = _admission()
    try:
        history = admission.read_history(admission.DEFAULT_HISTORY)
        if not isinstance(history, list):
            raise ValueError("not a history list")
        ledger = read_ledger()
    except (admission.InputError, OSError, TypeError, ValueError) as e:
        print("deferred_launch: no admission state, refused launches are "
              "retried in turn: %s" % e, file=err)
        return None
    return lambda keys, now: bucket_state(keys, pools, history, ledger, now)


def read_ledger():
    """Admission's reservation ledger, a dict with a dict of reservations.

    A missing ledger has none (admission_reservations.read_body). Raises
    OSError, or ValueError when there is no HOME to find it under or it
    is not such an object.
    """
    admission = _admission()
    path = admission.expand(admission.DEFAULT_RESERVATIONS)
    if path is None:
        raise ValueError("no HOME to find the ledger under")
    return admission.admission_reservations.read_body(path)


def admitted_running(proc_root):
    """The models of each foreman in `proc_root` an open reservation started.

    admission.reserved_running over the ledger (read_ledger): a foreman
    not yet admitted, or deferring, fills no pool (F1260). With no HOME,
    or a ledger that cannot be read or is not a ledger object, every
    foreman counts (admission.running_models), so the gap tells no pool
    idle that a run may fill. A missing ledger is an empty one.
    """
    admission = _admission()
    try:
        reservations = read_ledger()["reservations"]
    except (OSError, ValueError):
        return admission.running_models(proc_root, {os.getpid()})
    return admission.reserved_running(reservations, proc_root,
                                      {os.getpid()})


if __name__ == "__main__":
    sys.exit(main())
