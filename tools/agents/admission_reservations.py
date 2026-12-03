# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Admission's reservation ledger and waiting set.

A reservation holds its pools' slots from the decision that admits a job
until the job completes, fails or its holder dies. Nothing is charged in
points (F1276): a reservation's charges are empty, and the ledger keeps
the charge and meter fields only to read and expire those a ledger written
before then still holds. The caller holds one transaction across reading,
deciding and reserving all of a model's pools.
"""

import contextlib
import datetime
import json
import math
import os
import tempfile

import api_credit

# A coordinator turn's job_kind is this prefix and the turn's kind
# (admission.py check --turn cold or warm).
TURN_KIND_PREFIX = "turn/"
# The job kind of a turn that waits in an inbox, which resumes cold.
WAITING_TURN_KIND = TURN_KIND_PREFIX + "cold"
# The launcher environment a waiting launch keeps for its start, so that
# its end wakes its launcher and it runs under its launcher's Claude
# login: deferred_launch.py's LAUNCHER_ENV, which
# imports this module, so the names are repeated here and a test pins the
# two equal. None of them is a credential.
LAUNCH_ENV = ("DCFS_DISPATCHER_STATE", "DCFS_DISPATCHER",
              "DCFS_COORDINATOR", "DCFS_WORK_CLAIMS", "DCFS_TURN_RESERVATION",
              "CLAUDE_CONFIG_DIR")
# A routed waiting launch keeps the original argv beside its admitted route.
ROUTING_ENV = ("DCFS_ORIGINAL_ARGV",)
LAUNCH_FIELDS = ("argv", "cwd", "notify", "env", "step", "parent", "sources")
# The ledger's file name in the state directory, ~/.cache/dcfs:
# admission.py's DEFAULT_RESERVATIONS, and the dashboard's sweep, which
# reads it under its own state directory.
FILE_NAME = "admission_reservations.json"


def is_turn(entry):
    """Whether the reservation or waiting entry `entry` is a turn's.

    A coordinator turn's entry is started by its drainer, not as a
    launch.
    """
    return entry.get("kind") == "turn"


def points(value):
    try:
        return (isinstance(value, (int, float)) and not isinstance(value, bool)
                and math.isfinite(value) and value >= 0)
    except OverflowError:
        return False


def instant(value):
    """The timezone-qualified time `value` names; ValueError for anything
    else, so a corrupt ledger is no answer rather than a crash."""
    if not isinstance(value, str):
        raise ValueError("reservation time is not text")
    parsed = datetime.datetime.fromisoformat(value.replace("Z", "+00:00"))
    if parsed.tzinfo is None:
        raise ValueError("reservation time has no timezone")
    return parsed


def process_start_time(pid, proc_root="/proc"):
    """Identify a holder without mistaking a reused pid for the same start.

    Linux Documentation/filesystems/proc.rst, Table 1-4, and
    fs/proc/array.c:do_task_stat (Linux v7.3-rc7) put start_time in field 22.
    Count after the final ')' because comm can contain spaces and ')'.
    Only a missing process is evidence of death; other read errors and
    malformed stat data give no answer rather than releasing a live hold.
    """
    try:
        with open(os.path.join(proc_root, str(pid), "stat"), "rb") as stream:
            line = stream.read().decode("utf-8", "replace")
    except (FileNotFoundError, ProcessLookupError):
        return None
    end = line.rfind(")")
    fields = line[end + 1:].split() if end >= 0 else []
    if len(fields) < 20 or not fields[19].isdigit():
        raise ValueError("invalid holder process stat")
    return fields[19]


def process_holder(pid, proc_root="/proc"):
    """Return {"pid", "start_time"} for a live process.

    Raises ValueError when the process is missing.
    """
    holder = live_holder(pid, proc_root)
    if holder is None:
        raise ValueError("reservation holder is gone")
    return holder


def live_holder(pid, proc_root="/proc"):
    """Return {"pid", "start_time"} of a live process, or None.

    None says the process is missing.
    """
    started = process_start_time(pid, proc_root)
    if started is None:
        return None
    return {"pid": pid, "start_time": started}


def holder_identity(holder):
    """A reservation holder's identity, (pid, start_time), or None.

    The one rule every count of running foremen knows a holder by:
    a live_holder is the same process when both fields match, whatever
    else either has. None when `holder` is not an object.
    """
    if not isinstance(holder, dict):
        return None
    return holder.get("pid"), holder.get("start_time")


def reserved_positions(reservations, carried, holder):
    """The open reservations a process started, oldest first.

    Of `reservations` (a ledger body's), those not completed that the
    process carries (`carried`, its --reservation-id values) or whose
    holder is `holder` (holder_identity), its live_holder or None. Each
    is its position in the order admission reserved them in
    (formal/admission_one_slot.tla:Before): (1, serial, key) for a key
    Ledger.reserve numbered under the ledger's lock, and (0, created_at,
    key) for one made before reservations were numbered, which is older
    than every numbered one. An entry that is not an object starts
    nothing.
    """
    own = holder_identity(holder)
    positions = []
    for key, entry in reservations.items():
        if not isinstance(entry, dict) or entry.get("completed_at"):
            continue
        if key in carried or (own is not None and holder_identity(
                entry.get("holder")) == own):
            positions.append(
                (1, entry["serial"], key) if "serial" in entry
                else (0, str(entry.get("created_at", "")), key))
    return sorted(positions)


def read_body(path):
    """The ledger body at `path`, read with no lock to count runs by.

    A missing ledger is an empty one, as read has it. Unlike read, it
    does not check the whole ledger (Ledger): it checks only what a
    count of running foremen reads, that the reservations are objects
    with object holders and int numbers, so a fault in a field no count
    reads (a charge, a breach, a launch) leaves the count by reservation
    standing instead of counting every foreman. Raises OSError when it
    cannot be read, and ValueError when it is not JSON or fails that
    check.
    """
    try:
        with open(path, encoding="utf-8") as stream:
            body = json.load(stream)
    except FileNotFoundError:
        return {"version": 1, "reservations": {}, "breaches": {}}
    reservations = body.get("reservations") if isinstance(body, dict) else None
    if not isinstance(reservations, dict) or any(
            not isinstance(entry, dict)
            or not isinstance(entry.get("holder") or {}, dict)
            or type(entry.get("serial", 0)) is not int
            for entry in reservations.values()):
        raise ValueError("not a ledger object of reservations")
    return body


# An event is kept while its reservation is held and for a week after the
# last check that saw it held (its `seen`, else its `when`): the week of
# history the dashboard keeps (dashboard_lanes.WEEK), so the ledger
# rewritten at every check stays bounded (Hamming 402 and 413). A served
# mark (Ledger.reserve) is kept at least as long.
EVENT_RETENTION = datetime.timedelta(days=7)


def _check_turns(open_turns, exemptions):
    """Raise ValueError unless `open_turns` and `exemptions` are a ledger's
    open coordinator turns and exemption records (Ledger.seat_turn)."""
    if not isinstance(open_turns, dict) or not isinstance(exemptions, dict):
        raise ValueError("invalid coordinator turns")
    for key, entry in open_turns.items():
        if (not isinstance(key, str) or not key or not isinstance(entry, dict)
                or not isinstance(entry.get("seat"), str)
                or not entry["seat"]
                or not (entry.get("pool") is None
                        or isinstance(entry["pool"], str) and entry["pool"])
                or not (isinstance(entry.get("draws", []), list)
                        and all(isinstance(pool, str)
                                for pool in entry.get("draws", [])))
                or not (isinstance(entry.get("holder"), dict)
                        and type(entry["holder"].get("pid")) is int
                        and isinstance(entry["holder"].get("start_time"),
                                       str))):
            raise ValueError("invalid coordinator turn")
    for seat, records in exemptions.items():
        if not isinstance(seat, str) or not isinstance(records, dict):
            raise ValueError("invalid exemption records")
        for pool, record in records.items():
            if (not isinstance(pool, str) or not isinstance(record, dict)
                    or not isinstance(record.get("turn"), str)
                    or not isinstance(record.get("fed"), bool)):
                raise ValueError("invalid exemption record")


class Ledger:
    """One transaction's charges and durable uncertain-coverage events."""

    def __init__(self, body):
        if (not isinstance(body, dict) or type(body.get("version")) is not int
                or body["version"] != 1
                or not isinstance(body.get("reservations"), dict)
                or not isinstance(body.get("breaches"), dict)):
            raise ValueError("invalid reservation ledger")
        self.body = body
        arrivals = body.get("arrivals", 0)
        waiting = body.get("waiting", {})
        if (type(arrivals) is not int or arrivals < 0
                or not isinstance(waiting, dict)):
            raise ValueError("invalid waiting set")
        seen = set()
        for key, entry in waiting.items():
            _waiting_entry(key, entry, arrivals)
            if entry["arrival"] in seen or key in body["reservations"]:
                raise ValueError("duplicate waiting arrival or reservation")
            seen.add(entry["arrival"])
        if not isinstance(body.get("meters", {}), dict):
            raise ValueError("invalid reservation meters")
        served = body.get("served", {})
        if not isinstance(served, dict) or not all(
                isinstance(key, str) and key and isinstance(until, str)
                for key, until in served.items()):
            raise ValueError("invalid served marks")
        for until in served.values():
            instant(until)
        serials = body.get("serials", 0)
        if type(serials) is not int or serials < 0:
            raise ValueError("invalid reservation count")
        numbers = set()
        for entry in body["reservations"].values():
            if not isinstance(entry, dict) or "serial" not in entry:
                continue
            if (type(entry["serial"]) is not int
                    or not 0 < entry["serial"] <= serials
                    or entry["serial"] in numbers):
                raise ValueError("invalid reservation number")
            numbers.add(entry["serial"])
        for key, entry in body["reservations"].items():
            if (not isinstance(key, str) or not key
                    or not isinstance(entry, dict)
                    or not all(isinstance(entry.get(field), str)
                               and entry[field] for field in
                               ("owner", "provider", "created_at"))
                    or not isinstance(entry.get("charges"), dict)):
                raise ValueError("invalid reservation entry")
            if not isinstance(entry.get("cost_sources", {}), dict):
                raise ValueError("invalid reservation cost sources")
            if (not isinstance(entry.get("slot_pools", []), list)
                    or not all(isinstance(pool, str) and pool
                               for pool in entry.get("slot_pools", []))):
                raise ValueError("invalid reserved slots")
            if (entry.get("holder") is None and "holder" in entry
                    and "slot_pools" not in entry):
                # A null holder is a set reservation no process has claimed
                # yet (Ledger.unclaim); nothing else may have one.
                raise ValueError("invalid reservation holder")
            if entry.get("holder") is not None:
                holder = entry["holder"]
                if (not isinstance(holder, dict)
                        or type(holder.get("pid")) is not int
                        or holder["pid"] <= 0
                        or not isinstance(holder.get("start_time"), str)
                        or not holder["start_time"].isdigit()):
                    raise ValueError("invalid reservation holder")
            if "slot_pools" in entry and "holder" not in entry:
                raise ValueError("set reservation has no holder")
            if "kind" in entry and entry["kind"] not in ("launch", "turn"):
                raise ValueError("invalid reservation kind")
            if "launch" in entry:
                if entry.get("kind") != "launch":
                    raise ValueError("invalid launch: only a launch has one")
                check_launch(entry["launch"])
            instant(entry["created_at"])
            if ("completed_at" in entry
                    and instant(entry["completed_at"]) < instant(
                        entry["created_at"])):
                raise ValueError("reservation completed before creation")
            for pool, charge in entry["charges"].items():
                if (not isinstance(pool, str) or not pool
                        or not isinstance(charge, dict)
                        or not points(charge.get("points"))):
                    raise ValueError("invalid reservation charge")
                instant(charge["window_end"])
        for event in body["breaches"].values():
            if (not isinstance(event, dict)
                    or not all(isinstance(event.get(field), str)
                               for field in ("provider", "reservation", "pool",
                                             "owner", "created_at", "when"))
                    or not points(event.get("age_seconds"))):
                raise ValueError("invalid reservation breach")
            instant(event["created_at"])
            instant(event["when"])
            if "seen" in event:
                instant(event["seen"])
            if event.get("kind") == "cost unbounded" and not all(
                    isinstance(event.get(field), str) and event[field]
                    for field in ("job", "job_kind", "reason")):
                raise ValueError("invalid cost-unbounded event")
        for pool, reading in list(body.get("meters", {}).items()):
            if not isinstance(pool, str) or not isinstance(reading, dict):
                raise ValueError("invalid reservation meter")
            self.observe(pool, reading)
        _check_turns(body.get("turns", {}), body.get("exemptions", {}))

    def drop_turn(self, key):
        """The turn `key` has ended: it holds no slot and feeds nothing."""
        self.body.get("turns", {}).pop(key, None)

    def observe(self, pool, reading):
        if not points(reading["used_pct"]):
            raise ValueError("invalid meter points")
        instant(reading["when"])
        instant(reading["resets"])
        self.body.setdefault("meters", {})[pool] = {
            key: reading[key] for key in ("used_pct", "when", "resets")}

    def waiting(self):
        """The waiting entries; old ledgers need no schema rewrite to read."""
        return self.body.get("waiting", {})

    def join(self, key, owner, kind, pools, argv, now, launch=None):
        """Join or update work, retaining its first arrival and creation time.

        A busy coordinator does not lose its place when its waiting work
        changes.
        A launch may carry `launch`, what its starter needs to start it
        (check_launch); its reservation keeps it. A rejoin without one may
        not drop the one it has: Request joins only an absent entry, so the
        model has no such rejoin.
        """
        if key in self.body["reservations"]:
            raise ValueError("waiting id already reserved")
        previous = self.waiting().get(key)
        if previous and "launch" in previous and launch is None:
            raise ValueError("a rejoin of %s would drop the launch it waits "
                             "with" % key)
        arrival = (previous["arrival"] if previous else
                   self.body.get("arrivals", 0) + 1)
        entry = {"owner": owner, "kind": kind, "pools": list(pools),
                 "argv": list(argv), "arrival": arrival,
                 "created_at": (previous["created_at"] if previous else
                                now.isoformat())}
        if launch is not None:
            entry["launch"] = launch
        _waiting_entry(key, entry, max(arrival, self.body.get("arrivals", 0)))
        self.body["arrivals"] = max(arrival, self.body.get("arrivals", 0))
        self.body.setdefault("waiting", {})[key] = entry

    def remove(self, key):
        """Cancel waiting work without reusing its arrival number."""
        return self.body.get("waiting", {}).pop(key, None) is not None

    def withdraw(self, key, holder, now=None):
        """Cancel `key`: waiting, or reserved for nobody or for `holder`.

        formal/admission_join_withdraw.tla:Withdraw, Variant "tombstone".
        Returns "removed"; "held" when another process holds its open
        reservation; "served" when a decision reserved it (its mark,
        Ledger.reserve), the reservation has gone since, and the mark lasts
        at `now`, which no reconcile may have reached (None: the mark as
        it stands); or "none". `holder` None holds nothing."""
        if self.remove(key):
            return "removed"
        entry = self.body["reservations"].get(key)
        if (entry is not None and "slot_pools" in entry
                and not entry.get("completed_at")):
            if entry.get("holder") not in (None, holder):
                return "held"
            del self.body["reservations"][key]
            self.body.get("served", {}).pop(key, None)
            return "removed"
        until = self.body.get("served", {}).get(key)
        lasts = until is not None and (now is None or now < instant(until))
        return "served" if lasts else "none"

    def complete(self, key, now):
        self.drop_turn(key)
        entry = self.body["reservations"].get(key)
        if entry is not None:
            # Duplicate completion cannot backdate a release. A recorded
            # holder's death is handled separately, by Fail on an event.
            ended = max(now, instant(entry["created_at"]), instant(
                entry.get("completed_at", entry["created_at"])))
            entry["completed_at"] = ended.isoformat()

    def hold(self, key, holder):
        """formal/admission_holder_release.tla:Stamp: `holder` holds `key`.

        The open reservation `key` is stamped with `holder`, whoever held
        it. Returns False, stamping nothing, when it is completed or gone.
        """
        entry = self.body["reservations"].get(key)
        if entry is None or entry.get("completed_at"):
            return False
        entry["holder"] = holder
        return True

    def fail(self, key):
        """Fail: release a failed start.

        Completed work is left for reconcile to drop.
        """
        self.drop_turn(key)
        entry = self.body["reservations"].get(key)
        if entry is not None and not entry.get("completed_at"):
            del self.body["reservations"][key]

    def release_dead(self, proc_root, started):
        """Apply Fail on an event, never because a hold has aged.

        Fail releases reserved work only:
        a reservation whose holder is dead is kept if `started()`, the keys
        the running jobs carry, names it (F1202), and unclaimed work (a null
        holder) is kept. The holders are read before `started` is called
        (formal/admission_holder_release.tla:RunningKept): a holder read as
        dead launches nothing after, so a job it launched is in the scan
        unless it has ended, provided the holder did not exit between its
        job's fork and exec, after which the job is a foreman.py process
        whose argv carries --reservation-id K, as
        admission.py:running_models reads it (the model's obligation;
        subprocess.Popen returns only after the exec).

        An open coordinator turn that a ledger written before F1276 holds
        is dropped when its drainer is gone.
        A stat that is malformed or cannot be read raises, as for a
        reservation's holder.
        """
        for key, entry in list(self.body.get("turns", {}).items()):
            holder = entry["holder"]
            if (process_start_time(holder["pid"], proc_root)
                    != holder["start_time"]):
                self.drop_turn(key)
        dead = [key for key, entry in self.body["reservations"].items()
                if entry.get("holder") is not None
                and not entry.get("completed_at")
                and process_start_time(entry["holder"]["pid"], proc_root)
                != entry["holder"]["start_time"]]
        if dead:
            running = started()
            for key in dead:
                if key not in running:
                    self.fail(key)

    def unclaimed_launches(self):
        """The keys of the open unclaimed launches' reservations, oldest first.

        They are what claim stamps (F1202: the caller starts them). A
        turn's is not one: its drainer starts it, and a caller that exits
        first would leave it to release_dead (F1100).
        """
        return sorted(
            (key for key, entry in self.body["reservations"].items()
             if "holder" in entry and entry["holder"] is None
             and not is_turn(entry) and not entry.get("completed_at")),
            key=lambda key: (self.body["reservations"][key]["created_at"],
                             key))

    def claim(self, holder):
        """Stamp `holder` on each of unclaimed_launches; return their keys."""
        keys = self.unclaimed_launches()
        for key in keys:
            self.body["reservations"][key]["holder"] = dict(holder)
        return keys

    def unclaim(self, key):
        """Leave the open set reservation `key` to the next claim: its
        holder becomes null, which release_dead never fails (F1202)."""
        entry = self.body["reservations"].get(key)
        if (entry is not None and "slot_pools" in entry
                and not entry.get("completed_at")):
            entry["holder"] = None

    def reconcile(self, now):
        """Expire the charges whose window has ended, the reservations
        that hold nothing more, the served marks and the old events."""
        held = set(self.body["reservations"])
        for key, entry in list(self.body["reservations"].items()):
            for pool, charge in list(entry["charges"].items()):
                if now >= instant(charge["window_end"]):
                    del entry["charges"][pool]
            # A set reservation keeps its holder and launch while open, even
            # with no slot (a model of no pool): withdraw, fail or
            # release_dead end it, or completion here.
            if not entry["charges"] and (
                    "slot_pools" not in entry or entry.get("completed_at")):
                del self.body["reservations"][key]
        for key, until in list(self.body.get("served", {}).items()):
            if now >= instant(until):
                del self.body["served"][key]
        for event_key, event in list(self.body["breaches"].items()):
            if event["reservation"] in held:
                event["seen"] = now.isoformat()
            elif now - instant(event.get("seen", event["when"])) >= (
                    EVENT_RETENTION):
                del self.body["breaches"][event_key]

    def reserved(self, pool, excluding=None):
        return sum(entry["charges"].get(pool, {}).get("points", 0.0)
                   for key, entry in self.body["reservations"].items()
                   if key != excluding)

    def check_identity(self, key, owner, provider, charges):
        previous = self.body["reservations"].get(key)
        if previous is not None and (
                previous["owner"] != owner or previous["provider"] != provider
                or previous["charges"] != charges):
            raise ValueError(
                "reservation id reused with different work or cost")

    def reserve(self, key, owner, provider, charges, now, cost_sources=None,
                slot_pools=None, holder=None, hold_slots=False):
        """Reserve charges and slots for a key.

        `holder` is the caller's (pid, start_time) identity; without it,
        the parent process is read from /proc. A key of the waiting set
        holds its slots; so does one with `hold_slots`, a foreman's
        check of a run that may not wait (F1241), on `slot_pools`.
        """
        self.check_identity(key, owner, provider, charges)
        # No point charge is held for a zero-length/already-ended window.
        live = {pool: charge for pool, charge in charges.items()
                if instant(charge["window_end"]) > now and charge["points"] > 0}
        waiting = self.waiting().get(key)
        if (live or waiting or hold_slots) and (
                key not in self.body["reservations"]):
            # Numbered under the ledger's lock: the order reservations were
            # made in, which a clock stepped back cannot reorder
            # (reserved_positions, formal/admission_one_slot.tla:Before).
            serial = self.body.get("serials", 0) + 1
            self.body["serials"] = serial
            self.body["reservations"][key] = {
                "owner": owner, "provider": provider,
                "created_at": now.isoformat(), "charges": live,
                "serial": serial,
            }
            if cost_sources:
                self.body["reservations"][key]["cost_sources"] = cost_sources
            if hold_slots and not waiting:
                # The foreman that asked, admission's parent, holds its
                # slots until it completes or fails the key, or it dies
                # (release_dead).
                self.body["reservations"][key]["slot_pools"] = list(
                    slot_pools or [])
                self.body["reservations"][key]["holder"] = (
                    process_holder(os.getppid()) if holder is None
                    else dict(holder))
            if waiting:
                # Reserved work holds its slots, even on a pool with no
                # meter.
                self.body["reservations"][key]["slot_pools"] = (
                    waiting["pools"] if slot_pools is None else slot_pools)
                self.body["reservations"][key]["kind"] = waiting["kind"]
                if "launch" in waiting:
                    self.body["reservations"][key]["launch"] = (
                        waiting["launch"])
                self.body["reservations"][key]["holder"] = (
                    process_holder(os.getppid()) if holder is None
                    else dict(holder))
                # The mark that a decision served `key` (Ledger.withdraw)
                # lasts past its charges' latest window end, and at least
                # EVENT_RETENTION, as a window may end before a withdraw.
                ends = [instant(charge["window_end"])
                        for charge in live.values()]
                self.body.setdefault("served", {})[key] = max(
                    ends + [now + EVENT_RETENTION]).isoformat()
        self.reconcile(now)
        self.remove(key)

    def report(self, now):
        events = []
        for event in self.body["breaches"].values():
            events.append(dict(event, current_age_seconds=max(
                0.0, (now - instant(event["created_at"])).total_seconds())))
        return {"version": 1, "provider_coverage": "uncertain",
                "reservations": self.body["reservations"], "breaches": events,
                "meters": self.body.get("meters", {}),
                "accounted_points": {
                    pool: reading["used_pct"] + self.reserved(pool)
                    for pool, reading in self.body.get("meters", {}).items()}}


def _waiting_entry(key, entry, arrivals):
    """Refuse corrupt waiting work rather than silently skipping its place."""
    if (not isinstance(key, str) or not key or not isinstance(entry, dict)
            or not isinstance(entry.get("owner"), str) or not entry["owner"]
            or entry.get("kind") not in ("launch", "turn")
            or type(entry.get("arrival")) is not int
            or not 0 < entry["arrival"] <= arrivals
            or not isinstance(entry.get("pools"), list)
            or not all(isinstance(pool, str) and pool
                       for pool in entry["pools"])
            or not isinstance(entry.get("argv"), list)
            or not entry["argv"]
            or not all(isinstance(arg, str) for arg in entry["argv"])):
        raise ValueError("invalid waiting entry")
    instant(entry.get("created_at"))
    argv = entry["argv"]
    ids = []
    for index, arg in enumerate(argv):
        name, equals, value = arg.partition("=")
        if name in ("--now", "--join-set"):
            raise ValueError("waiting check retains time or join flag")
        if name == "--reservation-id":
            ids.append(value if equals else (
                argv[index + 1] if index + 1 < len(argv) else None))
    if argv[0] != "check" or ids != [key]:
        raise ValueError("waiting check has no matching reservation id")
    if "launch" in entry:
        if entry["kind"] != "launch":
            raise ValueError("invalid launch: only a launch has one")
        check_launch(entry["launch"])


def _strings(value):
    return isinstance(value, list) and all(
        isinstance(item, str) for item in value)


def check_launch(launch):
    """Refuse a launch object its starter could not start from.

    The object is deferred_launch.py's record less what the ledger already
    holds (the entries, pools and times): the argv and cwd foreman is
    started with, whom its end notifies, the launcher's LAUNCH_ENV, the
    step and parent it serves and each entry's source, or null where the
    launcher's chains could not be read. The started run reads the state
    file and the work claims of its env, so they must be an absolute path
    and JSON.
    """
    if (not isinstance(launch, dict) or set(launch) != set(LAUNCH_FIELDS)
            or not _strings(launch["argv"]) or not launch["argv"]
            or not isinstance(launch["cwd"], str)
            or not os.path.isabs(launch["cwd"])
            or not _strings(launch["notify"])
            or not isinstance(launch["env"], dict)
            or not set(launch["env"]) <= set(LAUNCH_ENV + ROUTING_ENV)
            or not all(isinstance(value, str)
                       for value in launch["env"].values())
            or not all(launch[field] is None or isinstance(launch[field], str)
                       for field in ("step", "parent"))
            or not (launch["sources"] is None or (
                isinstance(launch["sources"], dict) and all(
                    source in ("chain", "explicit")
                    for source in launch["sources"].values())))):
        raise ValueError("invalid launch")
    env = launch["env"]
    if not os.path.isabs(env.get("DCFS_DISPATCHER_STATE", "/")):
        raise ValueError("invalid launch: DCFS_DISPATCHER_STATE is not an "
                         "absolute path")
    if "DCFS_WORK_CLAIMS" in env:
        try:
            json.loads(env["DCFS_WORK_CLAIMS"])
        except ValueError as error:
            raise ValueError("invalid launch: DCFS_WORK_CLAIMS is not JSON "
                             "(%s)" % error) from error


def write(path, body):
    directory = os.path.dirname(os.path.abspath(path))
    # The exclusive lock is on a separate stable file, not this replacement.
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8",
                                     dir=directory, delete=False) as stream:
        temporary = stream.name
        try:
            json.dump(body, stream, allow_nan=False, sort_keys=True)
            stream.write("\n")
            stream.flush()
            os.fsync(stream.fileno())
            os.replace(temporary, path)
            fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY)
            try:
                os.fsync(fd)
            finally:
                os.close(fd)
        finally:
            if os.path.exists(temporary):
                os.unlink(temporary)


def read(path):
    """The ledger at `path` (an empty one when there is none), to read and
    change in memory only. It takes no lock: write replaces the file whole
    (rename(2)), so a reader sees one complete version (F1053)."""
    try:
        with open(path, encoding="utf-8") as stream:
            body = json.load(stream)
    except FileNotFoundError:
        body = {"version": 1, "reservations": {}, "breaches": {}}
    return Ledger(body)


@contextlib.contextmanager
def transaction(path):
    # api_credit.locked documents flock(2), the Python API and crash release;
    # the primitive is generic, and the quota ledger has its own path/schema.
    with api_credit.locked(path):
        ledger = read(path)
        yield ledger
        Ledger(ledger.body)
        write(path, ledger.body)
