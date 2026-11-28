# SPDX-License-Identifier: MIT
"""Admission CLI transactions with isolated pools, meters and ledger."""

import concurrent.futures
import datetime
import io
import json
import os
import tempfile
import threading
import types
import unittest
from unittest import mock

import admission
import admission_policy
import admission_reservations
import deferred_launch

NOW = datetime.datetime(2026, 11, 14, 12, tzinfo=datetime.timezone.utc)
RESET = NOW + datetime.timedelta(hours=1)


def _drop_use(rows):
    """Corrupts the first history row: it has no used_pct."""
    del rows[0]["used_pct"]


def _set_use(value):
    """A corruption that sets the first history row's used_pct to `value`."""
    def corrupt(rows):
        rows[0]["used_pct"] = value
    return corrupt


def _drop_reset(rows):
    """Corrupts the first history row: it has no resets."""
    del rows[0]["resets"]


def _null_reset(rows):
    """Corrupts the first history row: its resets is null."""
    rows[0]["resets"] = None


def _beside_an_older_valid_row(rows):
    """Corrupts the first history row's used_pct, after a valid copy of it
    read an hour before now."""
    older = dict(rows[0], when=(NOW - datetime.timedelta(hours=1)).isoformat())
    rows[0]["used_pct"] = "10"
    rows.insert(0, older)


def _reset_less_beside_an_older_valid_row(rows):
    """Drops the first history row's resets, after a valid copy of it read
    an hour before now."""
    older = dict(rows[0], when=(NOW - datetime.timedelta(hours=1)).isoformat())
    del rows[0]["resets"]
    rows.insert(0, older)


def _append_non_reading(rows):
    """Adds a history element that is no reading."""
    rows.append("not a reading")


class ReservationTest(unittest.TestCase):

    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.root = root.name
        self.pools = os.path.join(self.root, "pools.toml")
        self.history = os.path.join(self.root, "history.json")
        self.ledger = os.path.join(self.root, "reservations.json")
        self.measurements = os.path.join(self.root, "cost-measurements.json")
        with open(self.pools, "w", encoding="utf-8") as stream:
            stream.write('[[pool]]\nname = "one"\nkind = "weekly"\n'
                         'providers = ["test"]\ntarget = 95\n')
        self.meter(92)

    def test_reserve_uses_supplied_holder_without_reading_proc(self):
        """The caller's proc-root identity is sufficient to reserve a slot."""
        ledger = admission_reservations.Ledger({
            "version": 1, "reservations": {}, "breaches": {}})
        ledger.join("a", "owner", "launch", ["one"],
                    ["check", "--reservation-id", "a"], NOW)
        holder = {"pid": 123, "start_time": "100"}
        with mock.patch.object(admission_reservations, "process_holder",
                               side_effect=AssertionError("unexpected /proc")):
            ledger.reserve("a", "owner", "test", {}, NOW, holder=holder)
        self.assertEqual(ledger.body["reservations"]["a"]["holder"], holder)
        self.assertEqual(ledger.waiting(), {})

    def test_set_reservation_requires_holder_and_valid_kind(self):
        """formal/admission_waiting_set.tla:TypeOK/Fail identify every hold."""
        entry = {"owner": "o", "provider": "test",
                 "created_at": NOW.isoformat(), "charges": {},
                 "slot_pools": ["one"], "kind": "launch"}
        holder = {"pid": 123, "start_time": "100"}
        for bad in (entry, dict(entry, holder=holder, kind="other")):
            with self.subTest(entry=bad), self.assertRaises(ValueError):
                admission_reservations.Ledger({
                    "version": 1, "reservations": {"a": bad}, "breaches": {}})

    def test_reserve_numbers_each_new_reservation_under_the_lock(self):
        """The Go cap's order is the ledger's count, not the clock (F1260).

        The second reservation is made at an earlier time, as after a
        clock step back, and still gets the next number; reserving a key
        again keeps its number."""
        ledger = admission_reservations.Ledger({
            "version": 1, "reservations": {}, "breaches": {}})
        holder = {"pid": 123, "start_time": "100"}
        for key, now in (("a", NOW), ("b", NOW - datetime.timedelta(hours=1)),
                         ("a", NOW)):
            ledger.reserve(key, "owner", "test", {}, now,
                           slot_pools=["one"], holder=holder,
                           hold_slots=True)
        self.assertEqual(
            [ledger.body["reservations"][key]["serial"] for key in "ab"],
            [1, 2])
        self.assertEqual(ledger.body["serials"], 2)
        admission_reservations.Ledger(ledger.body)

    def test_malformed_reservation_numbers_are_refused(self):
        """A number is an int from 1 to the ledger's count, used once."""
        entry = {"owner": "o", "provider": "test",
                 "created_at": NOW.isoformat(), "charges": {}}
        for serials, numbers in ((2, (True,)), (2, (0,)), (2, (3,)),
                                 (2, (1, 1)), (True, (1,)), (-1, ())):
            body = {"version": 1, "breaches": {}, "serials": serials,
                    "reservations": {
                        "k%d" % i: dict(entry, serial=number)
                        for i, number in enumerate(numbers)}}
            with self.subTest(serials=serials, numbers=numbers), \
                    self.assertRaises(ValueError):
                admission_reservations.Ledger(body)

    def test_reserved_positions_go_by_number_after_older_keys(self):
        """formal/admission_one_slot.tla:Before, by the ledger's count.

        Keys from before the count came first, by their creation time;
        the numbered ones follow by number, whatever their clock says.
        A completed key, and one the process neither carries nor holds,
        start nothing."""
        held = {"pid": 12, "start_time": "12"}
        reservations = {
            "n2": {"created_at": "2026-11-28T00:00:00+00:00", "serial": 2,
                   "holder": held},
            "n1": {"created_at": "2026-11-28T00:00:09+00:00", "serial": 1},
            "old": {"created_at": "2026-11-28T00:00:30+00:00"},
            "done": {"created_at": "2026-11-28T00:00:01+00:00", "serial": 3,
                     "completed_at": "2026-11-28T00:00:02+00:00"},
            "other": {"created_at": "2026-11-28T00:00:01+00:00",
                      "serial": 4}}
        positions = admission_reservations.reserved_positions(
            reservations, {"n1", "old", "done"}, dict(held, extra=1))
        self.assertEqual([position[-1] for position in positions],
                         ["old", "n1", "n2"])

    def test_a_holder_is_known_by_its_pid_and_start_time(self):
        """One rule for every match of a process to the keys it holds."""
        self.assertEqual(admission_reservations.holder_identity(
            {"pid": 12, "start_time": "12", "extra": 1}), (12, "12"))
        for holder in (None, 5, ["pid"]):
            with self.subTest(holder=holder):
                self.assertIsNone(
                    admission_reservations.holder_identity(holder))

    def test_a_null_holder_is_valid_only_on_a_set_reservation(self):
        """A null holder is unclaimed set work; elsewhere it is refused.

        A set reservation (one with slot_pools) may be no process's yet
        (formal/admission_waiting_set.tla:Fail never applies to it); a
        reservation without slot_pools always has a holder or none at all.
        """
        entry = {"owner": "o", "provider": "test",
                 "created_at": NOW.isoformat(), "charges": {}}
        admission_reservations.Ledger({
            "version": 1, "breaches": {}, "reservations": {"a": dict(
                entry, slot_pools=["one"], kind="launch", holder=None)}})
        with self.assertRaisesRegex(ValueError, "invalid reservation holder"):
            admission_reservations.Ledger({
                "version": 1, "breaches": {},
                "reservations": {"a": dict(entry, holder=None)}})

    def set_ledger(self, holders):
        """A ledger of set reservations, `holders` mapping key to holder."""
        return admission_reservations.Ledger({
            "version": 1, "breaches": {}, "reservations": {
                key: {"owner": "o", "provider": "test",
                      "created_at": NOW.isoformat(), "charges": {},
                      "slot_pools": ["one"], "kind": "launch",
                      "holder": holder}
                for key, holder in holders.items()}})

    def proc_stat(self, pid, start):
        """Write `pid`'s /proc stat under the fixture with field 22 `start`."""
        directory = os.path.join(self.root, "proc", str(pid))
        os.makedirs(directory, exist_ok=True)
        with open(os.path.join(directory, "stat"), "w",
                  encoding="utf-8") as stream:
            stream.write("%d (starter) S %s %s 0 0\n" % (
                pid, " ".join(["0"] * 18), start))

    def test_claim_stamps_open_unclaimed_work_oldest_first(self):
        """claim orders by created_at, then key, and skips completed work."""
        ledger = self.set_ledger({key: None for key in "bacd"})
        reservations = ledger.body["reservations"]
        reservations["c"]["created_at"] = (
            NOW - datetime.timedelta(minutes=1)).isoformat()
        reservations["d"]["completed_at"] = NOW.isoformat()
        holder = {"pid": 7, "start_time": "100"}
        self.assertEqual(ledger.claim(holder), ["c", "a", "b"])
        for key in "abc":
            self.assertEqual(reservations[key]["holder"], holder)
        self.assertIsNone(reservations["d"]["holder"])

    def test_claim_leaves_a_turn_to_its_drainer(self):
        """A turn's reservation is its drainer's to start, not the caller's.

        Stamped with a caller that exits, it would be failed by the next
        release_dead; unclaimed, it holds its slot for the drainer.
        """
        ledger = self.set_ledger({"launch": None, "turn": None})
        ledger.body["reservations"]["turn"]["kind"] = "turn"
        holder = {"pid": 7, "start_time": "100"}
        self.assertEqual(ledger.claim(holder), ["launch"])
        self.assertIsNone(ledger.body["reservations"]["turn"]["holder"])

    def test_unclaimed_launches_are_what_claim_stamps(self):
        """unclaimed_launches names what claim would stamp, oldest first.

        It stamps nothing: the dashboard reads it to know whether the
        starter has work (F1100).
        """
        holder = {"pid": 7, "start_time": "100"}
        ledger = self.set_ledger({"b": None, "a": None, "turn": None,
                                  "held": holder, "done": None})
        reservations = ledger.body["reservations"]
        reservations["turn"]["kind"] = "turn"
        reservations["done"]["completed_at"] = NOW.isoformat()
        self.assertEqual(ledger.unclaimed_launches(), ["a", "b"])
        self.assertIsNone(reservations["a"]["holder"])
        self.assertEqual(ledger.claim(holder), ["a", "b"])

    def test_is_turn_names_a_turns_entry(self):
        """A reservation or a waiting entry is a turn's by its kind alone."""
        self.assertTrue(admission_reservations.is_turn({"kind": "turn"}))
        for entry in ({"kind": "launch"}, {}):
            with self.subTest(entry=entry):
                self.assertFalse(admission_reservations.is_turn(entry))

    def test_unclaim_leaves_reserved_work_to_the_next_claim(self):
        """unclaim nulls an open set reservation's holder, nothing else."""
        holder = {"pid": 7, "start_time": "100"}
        ledger = self.set_ledger({"a": holder, "done": holder})
        ledger.body["reservations"]["done"]["completed_at"] = NOW.isoformat()
        ledger.unclaim("a")
        ledger.unclaim("done")
        ledger.unclaim("gone")
        self.assertIsNone(ledger.body["reservations"]["a"]["holder"])
        self.assertEqual(ledger.body["reservations"]["done"]["holder"], holder)
        self.assertEqual(ledger.claim(holder), ["a"])

    def test_hold_stamps_open_work_only(self):
        """formal/admission_holder_release.tla:Stamp.

        hold makes the caller the holder of an open reservation, whoever
        held it, and refuses a completed or released one, stamping
        nothing.
        """
        starter = {"pid": 7, "start_time": "100"}
        foreman = {"pid": 8, "start_time": "200"}
        ledger = self.set_ledger({"open": starter, "done": starter})
        reservations = ledger.body["reservations"]
        reservations["done"]["completed_at"] = NOW.isoformat()
        self.assertTrue(ledger.hold("open", foreman))
        self.assertFalse(ledger.hold("done", foreman))
        self.assertFalse(ledger.hold("gone", foreman))
        self.assertEqual(reservations["open"]["holder"], foreman)
        self.assertEqual(reservations["done"]["holder"], starter)
        self.assertEqual(set(reservations), {"open", "done"})

    def test_release_dead_fails_dead_holders_no_running_job_carries(self):
        """formal/admission_holder_release.tla:Release, holders first.

        A dead holder's reservation is failed unless the scan of running
        jobs, made after the holders are read, names its key; unclaimed
        work and a live holder's are kept.
        """
        self.proc_stat(7, "100")
        ledger = self.set_ledger({
            "live": {"pid": 7, "start_time": "100"},
            "dead": {"pid": 7, "start_time": "99"},
            "started": {"pid": 8, "start_time": "100"},
            "unclaimed": None})
        ledger.release_dead(os.path.join(self.root, "proc"),
                            lambda: {"started"})
        self.assertEqual(set(ledger.body["reservations"]),
                         {"live", "started", "unclaimed"})

    def test_release_dead_reads_holders_before_running_jobs(self):
        """formal/admission_holder_release.tla:RunningKept.

        The starter launches its job and exits between release_dead's two
        reads: its holder was alive when read, so the reservation is kept,
        though the scan, made after the launch, missed the job.
        """
        self.proc_stat(7, "100")

        def launch_and_exit():
            self.proc_stat(7, "101")
            return set()

        ledger = self.set_ledger({"head": {"pid": 7, "start_time": "100"}})
        ledger.release_dead(os.path.join(self.root, "proc"), launch_and_exit)
        self.assertIn("head", ledger.body["reservations"])

    def test_reservation_failed_releases_and_claims_nothing(self):
        """formal/admission_waiting_set.tla:Fail is a release only (F1226).

        Foreman fails the reservations its admitted checks took when a later
        refusal stops its job. The release frees capacity and claims nothing:
        unclaimed set work stays unclaimed and the waiting set is untouched,
        for the starter's Decide to walk with the right holder. Completed
        work keeps its charge, and an unknown key is no error.
        """
        self.meter(90)
        for key in ("mine", "other", "done"):
            self.assertEqual(self.check(key, "1")[0], 0)
        self.complete("done", NOW + datetime.timedelta(seconds=10))
        argv = ["check", "--pool", "one", "--priority", "3",
                "--reservation-id", "queued"]
        with admission_reservations.transaction(self.ledger) as ledger:
            ledger.body["reservations"]["set"] = {
                "owner": "o", "provider": "test",
                "created_at": NOW.isoformat(), "charges": {},
                "slot_pools": ["one"], "kind": "launch", "holder": None}
            ledger.join("queued", "owner", "turn", ["one"], argv, NOW)
            waiting = json.loads(json.dumps(ledger.waiting()))
        out, err = io.StringIO(), io.StringIO()
        status = admission.main([
            "reservation-failed", "--reservation-id", "mine",
            "--reservation-id", "other", "--reservation-id", "done",
            "--reservation-id", "gone", "--reservations", self.ledger,
            "--now", (NOW + datetime.timedelta(seconds=20)).isoformat()],
            out, err)
        self.assertEqual((status, out.getvalue(), err.getvalue()), (0, "", ""))
        ledger = admission_reservations.read(self.ledger)
        self.assertEqual(set(ledger.body["reservations"]), {"done", "set"})
        self.assertIsNone(ledger.body["reservations"]["set"]["holder"])
        self.assertEqual(ledger.waiting(), waiting)

    def test_reservation_failed_without_a_ledger_is_no_answer(self):
        """A release whose ledger cannot be read or named records nothing,
        exits admission.NOT_CAPACITY and says why, as check does."""
        directory = os.path.join(self.root, "a-directory")
        os.mkdir(directory)
        cases = (
            ("unreadable", directory, {"HOME": self.root},
             "admission: release not recorded (IsADirectoryError: "),
            ("unnamed", "~/ledger.json", {},
             "admission: release not recorded (ValueError: no reservation "
             "ledger path)\n"),
        )
        for case, path, environ, said in cases:
            with self.subTest(case=case), \
                    mock.patch.dict(os.environ, environ, clear=True):
                out, err = io.StringIO(), io.StringIO()
                status = admission.main([
                    "reservation-failed", "--reservation-id", "mine",
                    "--reservations", path], out, err)
                self.assertEqual((status, out.getvalue()),
                                 (admission.NOT_CAPACITY, ""))
                self.assertTrue(err.getvalue().startswith(said),
                                err.getvalue())

    def test_old_ledgers_have_an_empty_waiting_set(self):
        """formal/admission_waiting_set.tla:Init, existing ledger schema."""
        ledger = admission_reservations.Ledger({
            "version": 1, "reservations": {}, "breaches": {}})
        self.assertEqual(ledger.waiting(), {})
        self.assertEqual(ledger.body.get("arrivals", 0), 0)

    def test_join_keeps_arrival_and_reserve_removes_waiting_atomically(self):
        """formal/admission_waiting_set.tla:Request/WalkStep/Message."""
        ledger = admission_reservations.Ledger({
            "version": 1, "reservations": {}, "breaches": {}})
        argv = ["check", "--pool", "one", "--priority", "3",
                "--reservation-id", "a"]
        ledger.join("a", "owner", "launch", ["one"], argv, NOW)
        first = dict(ledger.waiting()["a"])
        ledger.join("b", "owner", "turn", ["one"], argv[:-1] + ["b"], NOW)
        ledger.join("a", "better-owner", "turn", ["one"], argv, RESET)
        self.assertEqual(ledger.waiting()["a"]["arrival"], first["arrival"])
        self.assertEqual(ledger.waiting()["a"]["created_at"],
                         first["created_at"])
        self.assertEqual(ledger.body["arrivals"], 2)
        ledger.reserve("a", "owner", "test", {
            "one": {"points": 1, "window_end": RESET.isoformat()}}, NOW)
        self.assertEqual(set(ledger.waiting()), {"b"})
        self.assertTrue(ledger.remove("b"))
        self.assertFalse(ledger.remove("b"))

    def test_malformed_waiting_entries_are_not_silently_dropped(self):
        """formal/admission_waiting_set.tla:TypeOK."""
        entry = {"owner": "o", "kind": "turn", "arrival": 1,
                 "created_at": NOW.isoformat(), "pools": ["one"],
                 "argv": ["check", "--reservation-id", "a"]}
        broken = [{"waiting": []}, {"arrivals": True}, {"arrivals": -1}]
        for field, value in (("owner", ""), ("kind", "other"),
                             ("arrival", True), ("arrival", 0),
                             ("arrival", 3), ("created_at", "bad"),
                             ("created_at", 5), ("pools", "one"),
                             ("pools", [""]), ("argv", [1]),
                             ("argv", [])):
            broken.append({"waiting": {"a": dict(entry, **{field: value})}})
        for fields in broken:
            with self.subTest(fields=fields), self.assertRaises(ValueError):
                admission_reservations.Ledger(dict({
                    "version": 1, "reservations": {}, "breaches": {},
                    "arrivals": 1}, **fields))

    def meter(self, used, reset=RESET, when=NOW):
        with open(self.history, "w", encoding="utf-8") as stream:
            json.dump([{"pool": "one", "when": when.isoformat(),
                        "resets": reset.isoformat(), "used_pct": used}], stream)

    def check(self, key, bound="2", now=NOW, extra=(), deciding=True):
        out, err = io.StringIO(), io.StringIO()
        argv = ["check", "--model", "test/model", "--priority", "1",
                "--pools", self.pools,
                "--history", self.history, "--reservations", self.ledger,
                "--availability", os.path.join(self.root, "marks.json"),
                "--reservation-id", key, "--reservation-owner", "owner:" + key,
                "--now", now.isoformat(), *extra]
        if bound is not None:
            argv += ["--cost-bound-points", bound]
        if deciding:
            argv += ["--deciding"]
        status = admission.main(argv, out, err)
        return status, out.getvalue(), err.getvalue()

    def samples(self, points, job_kind="job", pool="one", **extra):
        rows = [dict({"pool": pool, "job_kind": job_kind, "points": value,
                      "source": "synthetic dashboard sample " + str(index),
                      "observed_at": NOW.isoformat(),
                      "read_at": NOW.isoformat()},
                     **extra) for index, value in enumerate(points)]
        with open(self.measurements, "w", encoding="utf-8") as stream:
            json.dump({"version": 1, "samples": rows}, stream)

    def report(self, now=NOW):
        out, err = io.StringIO(), io.StringIO()
        status = admission.main([
            "reservation-report", "--reservations", self.ledger,
            "--now", now.isoformat()], out, err)
        self.assertEqual((status, err.getvalue()), (0, ""))
        return json.loads(out.getvalue())

    def test_exempt_and_ordinary_checks_read_the_same_shared_charge(self):
        self.assertEqual(self.check("exempt")[0], 0)
        status, _, why = self.check("second", deciding=False)
        self.assertEqual(status, 1)
        self.assertIn("ceiling", why)
        self.assertEqual(set(self.report()["reservations"]), {"exempt"})
        self.assertEqual(self.report()["accounted_points"], {"one": 94})

    def test_a_report_leaves_the_ledger_byte_for_byte_unchanged(self):
        # A report reconciles in memory. Before the reset its
        # reconcile would stamp the held event's `seen`; after it, it
        # would drop the expired charge. Neither reaches the file.
        self.assertEqual(self.check("held")[0], 0)
        with open(self.ledger, "rb") as stream:
            before = stream.read()
        held = self.report(NOW + datetime.timedelta(minutes=1))
        self.assertEqual(set(held["reservations"]), {"held"})
        expired = self.report(RESET)
        self.assertEqual(expired["reservations"], {})
        with open(self.ledger, "rb") as stream:
            self.assertEqual(stream.read(), before)

    def test_a_report_without_a_ledger_creates_none(self):
        # The listing, not only the ledger: a report must not create the
        # lock file (reservations.json.lock) either.
        before = sorted(os.listdir(self.root))
        self.assertEqual(self.report()["reservations"], {})
        self.assertFalse(os.path.exists(self.ledger))
        self.assertEqual(sorted(os.listdir(self.root)), before)

    def preferred(self, points=2, **extra):
        return dict({"id": "preferred", "pool": "one", "priority": 1,
                     "cost_bound_points": points, "service_seconds": 1,
                     "ready": True, "committed": True,
                     "expires_at": RESET.isoformat()}, **extra)

    def session(self, name="foreman-7", messages=1, claims=None):
        """A coordinator session in a sessions directory, with `messages`
        waiting in its inbox, the first carrying `claims`."""
        sessions = os.path.join(self.root, "sessions")
        state = os.path.join(sessions, name + ".session.json")
        os.makedirs(state + ".inbox", exist_ok=True)
        with open(state, "w", encoding="utf-8") as stream:
            json.dump({"model": "test/model", "backend": "opencode"}, stream)
        for index in range(messages):
            path = os.path.join(state + ".inbox", "%020d" % index)
            with open(path, "w", encoding="utf-8") as stream:
                stream.write("DECIDING Main: the queued work\n")
            if claims and index == 0:
                os.setxattr(path, admission_policy.CLAIMS_ATTR,
                            json.dumps(claims).encode())
        return sessions, state

    def turn_samples(self, points=2, seconds=60):
        self.samples([points], job_kind="turn/cold", service_seconds=seconds)

    def queued_check(self, sessions, extra=()):
        return self.check(
            "lower", "2", deciding=False,
            extra=("--priority", "3", "--queued-from-sessions", sessions,
                   "--cost-measurements", self.measurements, *extra))

    def test_a_waiting_preferred_turn_is_queued_work_admission_sees(self):
        sessions, _ = self.session(claims=[{"owner": "worker", "priority": 1}])
        self.turn_samples()
        status, _, why = self.queued_check(sessions)
        self.assertEqual(status, 1, why)
        self.assertIn("preferred spend before expiry", why)
        self.assertIn("foreman-7.session.json", why)

    def test_a_waiting_turn_of_unmeasured_cost_is_no_evidence(self):
        sessions, _ = self.session(claims=[{"owner": "worker", "priority": 1}])
        self.samples([2], job_kind="job")
        status, _, why = self.queued_check(sessions)
        self.assertEqual((status, why), (0, ""))

    def blocked(self, until, claims=None, seconds=60, points=2,
                tried_at=None, step=None, parent=None):
        """A deferred launch of test/blocked, a model of pool "one", whose
        mark lasts `until` (None: until cleared), and the measured cost of
        a job there; returns the extra check flags that plan with it. `step`
        and `parent` are the labels the record keeps; the argv puts the step
        after the flags, where only foreman's parser finds it: the argv has
        the shape of foreman.py's real launch (python3 -I foreman.py
        --model X STEP ...)."""
        deferred = os.path.join(self.root, "deferred")
        deferred_launch.write(deferred, {
            "id": "dl-1-blocked", "since": 1, "entries": ["test/blocked"],
            "argv": ["python3", "-I", "foreman.py", "--model",
                     "test/blocked", *([step] if step else []), "-p", "x"],
            "step": step, "parent": parent,
            "env": {"DCFS_WORK_CLAIMS": json.dumps(
                claims or [{"owner": "worker", "priority": 1}])},
            **({} if tried_at is None else {"tried_at": tried_at})})
        with open(os.path.join(self.root, "marks.json"), "w",
                  encoding="utf-8") as stream:
            json.dump({"marks": {"test/blocked": {
                "until": None if until is None else until.isoformat(),
                "reason": "rate limited"}}}, stream)
        if points is not None:
            self.samples([points], service_seconds=seconds)
        sessions = os.path.join(self.root, "sessions")
        os.makedirs(sessions, exist_ok=True)
        return ("--chain-from", sessions, "--deferred-launches", deferred,
                "--efforts", os.path.join(self.root, "no-efforts.md"))

    def test_work_blocked_by_a_mark_ending_in_time_is_planned_demand(self):
        # F971: the mark ends 10 minutes before the hour's reset, and the
        # blocked job's 60 s fit, so its 2 points are held from this job.
        extra = self.blocked(NOW + datetime.timedelta(minutes=10))
        status, _, why = self.queued_check(os.path.join(self.root, "none"),
                                           extra=extra)
        self.assertEqual(status, 1, why)
        self.assertIn("preferred spend before expiry", why)
        self.assertIn("deferred:dl-1-blocked", why)

    def test_blocked_work_that_cannot_run_before_the_reset_holds_nothing(self):
        # A mark until cleared, one ending too late for the service, and
        # a cost not measured: none is known demand (Main 514).
        for until, points in ((None, 2), (RESET - datetime.timedelta(
                seconds=30), 2), (NOW + datetime.timedelta(minutes=10),
                                  None)):
            with self.subTest(until=until, points=points):
                if os.path.exists(self.measurements):
                    os.unlink(self.measurements)
                extra = self.blocked(until, points=points)
                status, _, why = self.queued_check(
                    os.path.join(self.root, "none"), extra=extra)
                self.assertEqual((status, why), (0, ""))

    def test_a_record_being_relaunched_is_no_demand_against_itself(self):
        # Hamming, Opus seat f971a (2): the sweep relaunches the record
        # (tried_at now) and its run asks admission for a fallback entry
        # on the same pool; its own blocked entry must not refuse it.
        extra = self.blocked(NOW + datetime.timedelta(minutes=10),
                             tried_at=NOW.timestamp())
        status, _, why = self.queued_check(os.path.join(self.root, "none"),
                                           extra=extra)
        self.assertEqual((status, why), (0, ""))

    def test_blocked_work_is_ranked_by_its_live_claims_only(self):
        # An expired claim of priority 1 lends the record nothing.
        extra = self.blocked(NOW + datetime.timedelta(minutes=10), claims=[
            {"owner": "worker", "priority": 1,
             "expires_at": (NOW - datetime.timedelta(minutes=1)).isoformat()}])
        status, _, why = self.queued_check(os.path.join(self.root, "none"),
                                           extra=extra)
        self.assertEqual((status, why), (0, ""))

    def outage_rank(self, claim, step=None, parent=None):
        """What the record of a launch of `step` (on `parent`) with the
        outage claim `claim` does to a priority-3 job: its check's
        (status, reason)."""
        extra = self.blocked(NOW + datetime.timedelta(minutes=10),
                             claims=[claim], step=step, parent=parent)
        status, _, why = self.queued_check(os.path.join(self.root, "none"),
                                           extra=extra)
        return status, why

    def test_an_outage_claim_ranks_only_the_deferred_launch_it_reaches(self):
        # F1001: a deferred launch keeps its launcher's claims
        # (deferred_launch.LAUNCHER_ENV), and a row-scoped outage claim
        # reaches only a run launched for its row
        # (admission_policy.run_work_claims): an unrelated F972's record is
        # rank 3, not outage work of rank 1. The argv has the step after
        # `--model X`, so the record's own labels name it.
        claim = {"owner": "outage:F1000", "priority": 1, "outage": "F1000"}
        for step, parent in (("F972", None), ("25.118", None),
                             ("F972", "F973-decide2"), (None, None)):
            with self.subTest(step=step, parent=parent):
                self.assertEqual(self.outage_rank(claim, step, parent),
                                 (0, ""))
        for step, parent in (("F1000", None), ("F1000s3", None),
                             ("F972", "F1000-decide2")):
            with self.subTest(step=step, parent=parent):
                status, why = self.outage_rank(claim, step, parent)
                self.assertEqual(status, 1, why)
                self.assertIn("deferred:dl-1-blocked", why)

    def test_a_record_with_a_label_that_is_no_string_is_no_outage_work(self):
        # A hand-edited record may hold anything in step and parent: such a
        # label names no row, and the check still answers.
        claim = {"owner": "outage:F1000", "priority": 1, "outage": "F1000"}
        for step, parent in ((7, None), (None, ["F1000"]), (True, 1.5)):
            with self.subTest(step=step, parent=parent):
                self.assertEqual(self.outage_rank(claim, step, parent),
                                 (0, ""))

    def test_a_coordinator_scoped_claim_ranks_every_deferred_launch(self):
        claim = {"owner": "outage:F1000", "priority": 1, "outage": "F1000",
                 "scope": "coordinator"}
        status, why = self.outage_rank(claim, "F972")
        self.assertEqual(status, 1, why)

    def test_lower_ranked_blocked_work_is_no_witness(self):
        extra = self.blocked(NOW + datetime.timedelta(minutes=10),
                             claims=[{"owner": "worker", "priority": 3}])
        status, _, why = self.check(
            "first", "2", deciding=False,
            extra=("--priority", "1", "--cost-measurements",
                   self.measurements, *extra))
        self.assertEqual((status, why), (0, ""))

    def test_a_session_is_not_queued_work_against_its_own_turn(self):
        sessions, state = self.session(
            claims=[{"owner": "worker", "priority": 1}])
        self.turn_samples()
        status, _, why = self.queued_check(
            sessions, extra=("--session-state", state))
        self.assertEqual((status, why), (0, ""))

    def test_a_session_with_an_empty_inbox_is_not_queued_work(self):
        sessions, _ = self.session(messages=0)
        self.turn_samples()
        status, _, why = self.queued_check(sessions)
        self.assertEqual((status, why), (0, ""))

    def test_unused_capacity_admits_lower_work_despite_burn_and_class(self):
        with open(self.history, "w", encoding="utf-8") as stream:
            json.dump([{"pool": "one", "when": (NOW - datetime.timedelta(
                hours=1)).isoformat(), "resets": RESET.isoformat(),
                "used_pct": 0}, {"pool": "one", "when": NOW.isoformat(),
                "resets": RESET.isoformat(), "used_pct": 92}], stream)
        status, _, why = self.check("fit-lower", "1", deciding=False,
                                    extra=("--coordinator", "Lamport"))
        self.assertEqual((status, why), (0, ""))

    def test_a_preferred_job_does_not_withhold_work_when_both_fit(self):
        queued = json.dumps([self.preferred(points=1)])
        status, _, why = self.check("surplus", "1", deciding=False,
            extra=("--priority", "3", "--queued", queued))
        self.assertEqual((status, why), (0, ""))

    def test_scarcity_refusal_names_preferred_spend_before_expiry(self):
        queued = json.dumps([self.preferred(points=2)])
        status, _, why = self.check("scarce", "2", deciding=False,
            extra=("--priority", "3", "--queued", queued))
        self.assertEqual(status, 1)
        self.assertIn("preferred", why)
        self.assertIn("expires_at", why)
        self.assertIn("committed_points", why)

    def test_zero_window_admits_fit_work_without_future_holds(self):
        with open(self.pools, "a", encoding="utf-8") as stream:
            stream.write("window_seconds = 0\nhold_over_pace = true\n")
        status, _, why = self.check("instant-fit", "1", deciding=False,
            extra=("--priority", "3",
                   "--queued", json.dumps([self.preferred(points=3)])))
        self.assertEqual((status, why), (0, ""))

    def test_expiring_worker_quota_can_require_its_coordinator_slot_first(self):
        with open(self.pools, "a", encoding="utf-8") as stream:
            stream.write("concurrency = 1\n")
        claim = {"owner": "worker-on-other-pool", "priority": 3,
                 "pool": "other", "points": 4,
                 "expires_at":
                     (NOW + datetime.timedelta(seconds=3)).isoformat(),
                 "remaining_service_seconds": 1}
        preferred = self.preferred(points=1, priority=3, work_claims=[claim])
        status, _, why = self.check("unrelated", "1", deciding=False,
            extra=("--priority", "3", "--service-seconds", "3",
                   "--queued", json.dumps([preferred])))
        self.assertEqual(status, 1)
        self.assertIn("worker-on-other-pool", why)
        self.assertIn("service", why)

    def test_a_prerequisite_uses_work_priority_and_charges_its_own_pool(self):
        claim = {"owner": "worker", "priority": 1, "pool": "other",
                 "points": 20, "expires_at": RESET.isoformat()}
        queued = json.dumps([self.preferred(points=2, priority=2)])
        status, _, why = self.check("coordinator", "2", deciding=False,
            extra=("--coordinator", "Lamport", "--queued", queued,
                   "--work-claims", json.dumps([claim])))
        self.assertEqual((status, why), (0, ""))
        entry = self.report()["reservations"]["coordinator"]
        self.assertEqual(set(entry["charges"]), {"one"})
        self.assertEqual(entry["charges"]["one"]["points"], 2)

    def test_a_work_claim_is_not_overridden_by_a_better_coordinator_class(self):
        claim = {"owner": "lower-work", "priority": 3}
        status, _, why = self.check("lower-work", "2", deciding=False,
            extra=("--coordinator", "Hamming", "--queued",
                   json.dumps([self.preferred(points=2, priority=2)]),
                   "--work-claims", json.dumps([claim])))
        self.assertEqual(status, 1)
        self.assertIn("preferred spend", why)

    def test_a_newer_meter_does_not_release_an_uncertain_completed_charge(self):
        self.assertEqual(self.check("done")[0], 0)
        later = NOW + datetime.timedelta(minutes=1)
        self.meter(94, when=later)
        status, _, why = self.check("next", "1", later)
        self.assertEqual(status, 1)
        self.assertIn("ceiling", why)
        event, = self.report(later)["breaches"]
        self.assertEqual((event["provider"], event["reservation"],
                          event["owner"]),
                         ("test", "done", "owner:done"))
        self.assertEqual(event["current_age_seconds"], 60)

    def test_two_simultaneous_checks_cannot_both_spend_the_same_headroom(self):
        ready = threading.Barrier(2)

        def attempt(key):
            ready.wait()
            return self.check(key)[0]

        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as workers:
            results = list(workers.map(attempt, ("a", "b")))
        self.assertEqual(sorted(results), [0, 1])
        self.assertEqual(len(self.report()["reservations"]), 1)

    def test_a_retry_of_the_same_work_is_idempotent(self):
        self.assertEqual(self.check("same")[0], 0)
        self.assertEqual(self.check("same")[0], 0)
        self.assertEqual(self.report()["reservations"]["same"]["charges"],
                         {"one": {"points": 2,
                                  "window_end": RESET.isoformat()}})

    def test_a_reused_id_cannot_silently_change_the_cost(self):
        self.assertEqual(self.check("same")[0], 0)
        status, _, why = self.check("same", "1")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertIn("reused", why)

    def test_a_charge_expires_at_its_own_reset_without_a_measured_lag(self):
        self.assertEqual(self.check("old")[0], 0)
        self.assertIn("old", self.report(RESET - datetime.timedelta(
            microseconds=1))["reservations"])
        self.meter(92, RESET + datetime.timedelta(hours=1), RESET)
        self.assertEqual(self.check("new", now=RESET)[0], 0)
        report = self.report(RESET)
        self.assertEqual(set(report["reservations"]), {"new"})
        self.assertTrue(any(event["reservation"] == "old"
                            for event in report["breaches"]))

    def test_covered_completion_releases_headroom_inside_the_lock(self):
        self.assertEqual(self.check("completed")[0], 0)
        end = NOW + datetime.timedelta(seconds=10)
        self.assertEqual(admission.main([
            "reservation-complete", "--reservation-id", "completed",
            "--reservations", self.ledger, "--now", end.isoformat()],
            io.StringIO(), io.StringIO()), 0)
        at_read = NOW + datetime.timedelta(seconds=70)
        self.meter(94, when=at_read)
        self.assertEqual(self.check("no-coverage", "1", now=at_read)[0], 1)
        with open(self.measurements, "w", encoding="utf-8") as stream:
            json.dump({"version": 1, "coverage": {"one": {
                "lag_seconds": 60, "source": "synthetic pool calibration",
                "observed_at": NOW.isoformat(), "read_at": NOW.isoformat()}}},
                stream)
        status, _, why = self.check("fit", "1", now=at_read, extra=(
            "--cost-measurements", self.measurements))
        self.assertEqual((status, why), (0, ""))
        report = self.report(at_read)
        self.assertEqual(set(report["reservations"]), {"fit"})
        self.assertEqual(report["accounted_points"], {"one": 95})

    def complete(self, key, when):
        self.assertEqual(admission.main([
            "reservation-complete", "--reservation-id", key,
            "--reservations", self.ledger, "--now", when.isoformat()],
            io.StringIO(), io.StringIO()), 0)

    def test_a_completed_charge_without_coverage_releases_after_the_lag(self):
        # F983 (Main 491): with no measured coverage for the pool, every
        # completed charge was held to the window's end beside the meter
        # that already counted its spend, and the pool refused everyone.
        week = NOW + datetime.timedelta(days=5)
        self.meter(90, reset=week)
        self.assertEqual(self.check("done")[0], 0)
        ended = NOW + datetime.timedelta(seconds=10)
        self.complete("done", ended)
        # The bound a pool with no measured lag is given.
        lag = datetime.timedelta(hours=1)
        early = ended + lag - datetime.timedelta(seconds=1)
        self.meter(91, reset=week, when=early)
        status, _, why = self.check("early", "4", now=early)
        self.assertEqual(status, 1, why)
        later = ended + lag
        self.meter(91, reset=week, when=later)
        status, _, why = self.check("next", "4", now=later)
        self.assertEqual((status, why), (0, ""))
        report = self.report(later)
        self.assertEqual(set(report["reservations"]), {"next"})
        self.assertTrue(any(event["kind"] == "meter covered"
                            and event["reservation"] == "done"
                            for event in report["breaches"]))

    def test_a_measured_lag_over_the_hour_holds_through_every_reconcile(self):
        # F983 (Hamming's seat f983b): the expiry passes before pricing and
        # in the report ran without the measurements, and released at the
        # assumed hour a charge whose pool's measured lag is longer.
        week = NOW + datetime.timedelta(days=5)
        self.meter(90, reset=week)
        self.assertEqual(self.check("done")[0], 0)
        self.complete("done", NOW)
        with open(self.measurements, "w", encoding="utf-8") as stream:
            json.dump({"version": 1, "coverage": {"one": {
                "lag_seconds": 3 * 3600,
                "source": "synthetic three-hour calibration",
                "observed_at": NOW.isoformat(),
                "read_at": NOW.isoformat()}}}, stream)
        later = NOW + datetime.timedelta(hours=2)
        self.meter(91, reset=week, when=later)
        self.assertIn("done", self.report(later)["reservations"])
        status, _, why = self.check("next", "4", now=later, extra=(
            "--cost-measurements", self.measurements))
        self.assertEqual(status, 1, why)
        self.assertIn("done", self.report(later)["reservations"])

    def test_an_unreadable_measurements_file_releases_at_the_hour(self):
        # F983 (Main 491; Hamming's seat f983b): an unreadable file names no
        # valid lag, so the charge gets the assumed hour, not the reset.
        week = NOW + datetime.timedelta(days=5)
        self.meter(90, reset=week)
        self.assertEqual(self.check("done")[0], 0)
        self.complete("done", NOW)
        with open(self.measurements, "w", encoding="utf-8") as stream:
            stream.write("{not json")
        later = NOW + datetime.timedelta(hours=1)
        self.meter(91, reset=week, when=later)
        status, _, why = self.check("next", "4", now=later, extra=(
            "--cost-measurements", self.measurements))
        self.assertEqual((status, why), (0, ""))
        self.assertEqual(set(self.report(later)["reservations"]), {"next"})

    def test_a_zero_length_window_keeps_no_reservation(self):
        with open(self.pools, "a", encoding="utf-8") as stream:
            stream.write("window_seconds = 0\n")
        self.assertEqual(self.check("instant")[0], 0)
        self.assertEqual(self.report()["reservations"], {})
        self.assertEqual(self.report()["breaches"], [])

    def test_a_missing_cost_envelope_is_admitted_uncharged_and_reported(self):
        status, out, why = self.check("unknown", None)
        self.assertEqual((status, why), (0, ""))
        self.assertIn("admitted: test/model", out)
        report = self.report()
        self.assertEqual(report["reservations"], {})
        event, = report["breaches"]
        self.assertEqual((event["kind"], event["pool"], event["job"],
                          event["owner"]),
                         ("cost unbounded", "one", "unknown", "owner:unknown"))

    def test_missing_cost_does_not_refuse_otherwise_fit_ordinary_work(self):
        status, _, why = self.check("ordinary", None, deciding=False)
        self.assertEqual((status, why), (0, ""))
        event, = self.report()["breaches"]
        self.assertEqual(event["kind"], "cost unbounded")

    def test_unknown_cost_does_not_ignore_fully_reserved_capacity(self):
        self.assertEqual(self.check("full", "3")[0], 0)
        status, _, why = self.check("unknown-after-full", None)
        self.assertEqual(status, 1)
        self.assertIn("ceiling", why)
        self.assertFalse(any(event["kind"] == "cost unbounded"
                             for event in self.report()["breaches"]))

    def test_missing_cost_is_reported_even_in_a_zero_length_window(self):
        with open(self.pools, "a", encoding="utf-8") as stream:
            stream.write("window_seconds = 0\n")
        self.assertEqual(self.check("instant-unknown", None)[0], 0)
        report = self.report()
        self.assertEqual(report["reservations"], {})
        event, = report["breaches"]
        self.assertEqual(event["kind"], "cost unbounded")

    def test_the_measured_maximum_not_the_median_is_charged(self):
        self.samples([0.5, 2, 1])
        self.assertEqual(self.check("measured", None, extra=(
            "--cost-measurements", self.measurements))[0], 0)
        report = self.report()
        entry = report["reservations"]["measured"]
        self.assertEqual(entry["charges"]["one"]["points"], 2)
        source = entry["cost_sources"]["one"]
        self.assertEqual((source["kind"], source["job_kind"],
                          source["read_at"]),
                         ("measured maximum", "job", NOW.isoformat()))
        self.assertIn("synthetic dashboard sample", source["source"])
        self.assertFalse(any(event["kind"] == "cost unbounded"
                             for event in report["breaches"]))

    def test_another_pool_or_kind_is_not_a_cost_measurement_for_this_job(self):
        for kind, pool in (("review", "one"), ("job", "other")):
            with self.subTest(kind=kind, pool=pool):
                self.samples([2], job_kind=kind, pool=pool)
                key = kind + pool
                self.assertEqual(self.check(key, None, extra=(
                    "--cost-measurements", self.measurements))[0], 0)
        report = self.report()
        self.assertEqual(report["reservations"], {})
        self.assertEqual(len(report["breaches"]), 2)
        self.assertTrue(all(event["kind"] == "cost unbounded"
                            for event in report["breaches"]))

    def test_explicit_job_kind_selects_its_own_measured_cost(self):
        self.samples([1, 2], job_kind="review")
        status, _, _ = self.check("review", None, extra=(
            "--job-kind", "review", "--cost-measurements", self.measurements))
        self.assertEqual(status, 0)
        entry = self.report()["reservations"]["review"]
        self.assertEqual(entry["charges"]["one"]["points"], 2)
        self.assertEqual(entry["cost_sources"]["one"]["job_kind"], "review")

    def test_unavailable_measurements_do_not_refuse_fit_work(self):
        for text in (None, "not json"):
            with self.subTest(text=text):
                if text is not None:
                    with open(self.measurements, "w", encoding="utf-8") as out:
                        out.write(text)
                key = str(text)
                status, _, why = self.check(key, None, extra=(
                    "--cost-measurements", self.measurements))
                self.assertEqual((status, why), (0, ""))
        self.assertEqual(len(self.report()["breaches"]), 2)

    def test_future_or_uncited_samples_do_not_become_measured_envelopes(self):
        cases = ({"read_at": (NOW + datetime.timedelta(seconds=1)).isoformat()},
                 {"source": ""}, {"observed_at": "not a time"})
        for index, fields in enumerate(cases):
            self.samples([2], **fields)
            self.assertEqual(self.check(str(index), None, extra=(
                "--cost-measurements", self.measurements))[0], 0)
        report = self.report()
        self.assertEqual(report["reservations"], {})
        self.assertEqual(len(report["breaches"]), len(cases))

    def test_a_measured_zero_is_not_the_same_as_unknown_cost(self):
        self.samples([0])
        self.assertEqual(self.check("zero-measured", None, extra=(
            "--cost-measurements", self.measurements))[0], 0)
        report = self.report()
        self.assertEqual(report["reservations"], {})
        self.assertEqual(report["breaches"], [])

    def test_an_explicit_envelope_takes_precedence_over_measured_samples(self):
        self.samples([2])
        self.assertEqual(self.check("explicit", "1", extra=(
            "--cost-measurements", self.measurements))[0], 0)
        entry = self.report()["reservations"]["explicit"]
        self.assertEqual(entry["charges"]["one"]["points"], 1)
        self.assertEqual(entry["cost_sources"]["one"]["kind"],
                         "explicit envelope")

    def test_unknown_cost_events_are_idempotent_and_survive_window_reset(self):
        self.assertEqual(self.check("same-unknown", None)[0], 0)
        self.assertEqual(self.check("same-unknown", None)[0], 0)
        report = self.report(RESET)
        self.assertEqual(report["reservations"], {})
        event, = report["breaches"]
        self.assertEqual(event["kind"], "cost unbounded")

    def test_a_retry_keeps_its_known_cost_when_evidence_is_unavailable(self):
        self.samples([2])
        self.assertEqual(self.check("retry-evidence", None, extra=(
            "--cost-measurements", self.measurements))[0], 0)
        status, _, why = self.check("retry-evidence", None)
        self.assertEqual((status, why), (0, ""))
        entry = self.report()["reservations"]["retry-evidence"]
        self.assertEqual(entry["charges"]["one"]["points"], 2)

    def test_a_retry_keeps_its_first_cost_when_the_measurement_moved(self):
        # Hamming 402: the same work retried after a new measurement is
        # still the same work, not a reused id with a different cost.
        evidence = ("--cost-measurements", self.measurements)
        self.samples([2])
        self.assertEqual(self.check("retry", None, extra=evidence)[0], 0)
        self.samples([3])
        status, _, why = self.check("retry", None, extra=evidence)
        self.assertEqual((status, why), (0, ""))
        entry = self.report()["reservations"]["retry"]
        self.assertEqual(entry["charges"]["one"]["points"], 2)

    def test_turn_measurements_do_not_price_a_warm_turn_as_a_cold_one(self):
        self.samples([2], job_kind="turn/cold")
        evidence = ("--cost-measurements", self.measurements)
        self.assertEqual(self.check("cold", None, extra=(
            *evidence, "--turn", "cold"))[0], 0)
        self.assertEqual(self.check("warm", None, extra=(
            *evidence, "--turn", "warm"))[0], 0)
        report = self.report()
        self.assertEqual(set(report["reservations"]), {"cold"})
        self.assertTrue(any(event.get("job_kind") == "turn/warm"
                            and event["kind"] == "cost unbounded"
                            for event in report["breaches"]))

    def test_cost_knowledge_is_per_pool_not_per_model(self):
        with open(self.pools, "a", encoding="utf-8") as stream:
            stream.write('[[pool]]\nname = "two"\nkind = "weekly"\n'
                         'providers = ["test"]\ntarget = 95\n')
        with open(self.history, encoding="utf-8") as stream:
            rows = json.load(stream)
        rows.append(dict(rows[0], pool="two"))
        with open(self.history, "w", encoding="utf-8") as stream:
            json.dump(rows, stream)
        self.samples([2], pool="one")
        self.assertEqual(self.check("mixed", None, extra=(
            "--cost-measurements", self.measurements))[0], 0)
        report = self.report()
        self.assertEqual(set(report["reservations"]["mixed"]["charges"]),
                         {"one"})
        unknown, = [event for event in report["breaches"]
                    if event["kind"] == "cost unbounded"]
        self.assertEqual(unknown["pool"], "two")

    def test_invalid_measurement_shapes_and_costs_are_not_evidence(self):
        cases = ([2], {"version": True, "samples": []},
                 {"version": 1, "samples": "none"},
                 {"version": 1, "samples": [None]})
        for index, body in enumerate(cases):
            with open(self.measurements, "w", encoding="utf-8") as stream:
                json.dump(body, stream)
            self.assertEqual(self.check("shape" + str(index), None, extra=(
                "--cost-measurements", self.measurements))[0], 0)
        for value in (True, -1, float("inf")):
            self.samples([value])
            self.assertEqual(self.check("cost" + str(value), None, extra=(
                "--cost-measurements", self.measurements))[0], 0)
        self.assertEqual(self.report()["reservations"], {})

    def test_a_pool_specific_envelope_can_be_configured(self):
        with open(self.pools, "a", encoding="utf-8") as stream:
            stream.write("job_cost_bound_points = 2\n")
        self.assertEqual(self.check("configured", None)[0], 0)
        self.assertEqual(len(self.report()["reservations"]), 1)

    def test_a_reset_meter_is_a_new_window_at_what_was_charged_since(self):
        # F966 (Main 448): at a reset the meter starts again at zero, and
        # what was charged since is held in the ledger; no reading is
        # needed to know it.
        self.meter(92, reset=NOW, when=NOW - datetime.timedelta(hours=2))
        self.assertEqual(self.check("first")[0], 0)
        charge = self.report()["reservations"]["first"]["charges"]["one"]
        self.assertEqual(
            admission_reservations.instant(charge["window_end"]),
            NOW + datetime.timedelta(days=7))
        # 2 charged since the reset, plus 94, exceeds the target of 95, so
        # it is refused; 93 fits.
        status, _, why = self.check("second", bound="94")
        self.assertEqual(status, 1)
        self.assertIn("ceiling", why)
        self.assertEqual(self.check("third", bound="93")[0], 0)

    def test_a_reset_a_second_short_of_a_window_ago_is_a_new_window(self):
        week = datetime.timedelta(days=7)
        self.meter(92, reset=NOW - week + datetime.timedelta(seconds=1),
                   when=NOW - week)
        # A fit job is admitted: the new window is read now, not a week
        # ago, so it is no stale reading (Hamming, F966 B1).
        status, _, why = self.check("new")
        self.assertEqual(status, 0, why)

    def test_a_reset_days_ago_of_a_weekly_window_is_a_fresh_window(self):
        # A weekly window reset three days ago, with no reading since: the
        # new window is known now, so a one-day staleness does not refuse it.
        self.meter(92, reset=NOW - datetime.timedelta(days=3),
                   when=NOW - datetime.timedelta(days=3, hours=1))
        status, _, why = self.check("new")
        self.assertEqual(status, 0, why)

    def test_a_reset_crossed_while_waiting_for_the_lock_is_a_new_window(self):
        # A live check (no --now) samples the time again once it holds the
        # ledger's lock; the window that reset meanwhile is a new window
        # there too, not an expired one (Hamming, F966 B3).
        self.meter(92, reset=NOW, when=NOW - datetime.timedelta(hours=2))
        second = datetime.timedelta(seconds=1)
        # The first sample is before the reset, every later one after it.
        times = [NOW - second, NOW + second]

        class Clock(datetime.datetime):
            @classmethod
            def now(cls, tz=None):
                del tz
                return times.pop(0) if len(times) > 1 else times[0]

        clock = types.SimpleNamespace(**vars(datetime))
        clock.datetime = Clock
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(admission, "datetime", clock):
            status = admission.main([
                "check", "--model", "test/model", "--priority", "1",
                "--pools", self.pools, "--history", self.history,
                "--reservations", self.ledger,
                "--availability", os.path.join(self.root, "marks.json"),
                "--reservation-id", "live", "--reservation-owner", "o",
                "--cost-bound-points", "2", "--deciding"], out, err)
        self.assertEqual(status, 0, err.getvalue())
        charge = self.report(NOW + second)["reservations"]["live"][
            "charges"]["one"]
        self.assertEqual(
            admission_reservations.instant(charge["window_end"]),
            NOW + datetime.timedelta(days=7))

    def test_a_reset_a_window_ago_is_still_no_answer(self):
        # A whole window with no reading: the meter is stale, not reset.
        week = datetime.timedelta(days=7)
        self.meter(0, reset=NOW - week, when=NOW - week)
        status, _, why = self.check("expired")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertIn("expired quota window", why)

    def two_windows_of_one_meter(self, gone_reset, week_when,
                                 gone_meter="m"):
        """Pool `one` (weekly) read at `week_when`, and pool `gone`
        (session, meter `gone_meter`) last read with a reset at
        `gone_reset`; both charge the job's provider."""
        with open(self.pools, "w", encoding="utf-8") as stream:
            stream.write(
                '[[pool]]\nname = "one"\nkind = "weekly"\nmeter = "m"\n'
                'providers = ["test"]\ntarget = 95\n'
                '[[pool]]\nname = "gone"\nkind = "session"\n'
                'meter = "%s"\nproviders = ["test"]\n' % gone_meter)
        hour = datetime.timedelta(hours=1)
        rows = [{"pool": "gone", "when": (gone_reset - hour).isoformat(),
                 "resets": gone_reset.isoformat(), "used_pct": 27},
                # F966: the stale row the dashboard rewrote as fresh.
                {"pool": "gone", "when": (NOW - hour).isoformat(),
                 "resets": gone_reset.isoformat(), "used_pct": 27},
                {"pool": "one", "when": week_when.isoformat(),
                 "resets": RESET.isoformat(), "used_pct": 10}]
        with open(self.history, "w", encoding="utf-8") as stream:
            json.dump(rows, stream)

    def test_a_window_its_meter_stopped_reporting_drops_out(self):
        # F966 (Main 449): the Claude panel stopped drawing the session
        # window while it kept reading the week. The session pool is gone,
        # not stale: it neither refuses nor is charged.
        self.two_windows_of_one_meter(
            gone_reset=NOW - datetime.timedelta(days=14),
            week_when=NOW - datetime.timedelta(minutes=10))
        self.assertEqual(self.check("job")[0], 0)
        charges = self.report()["reservations"]["job"]["charges"]
        self.assertEqual(set(charges), {"one"})

    def test_a_window_whose_meter_read_nothing_since_is_stale(self):
        # No reading of the meter since the window ended: no answer.
        self.two_windows_of_one_meter(
            gone_reset=NOW - datetime.timedelta(hours=6),
            week_when=NOW - datetime.timedelta(hours=7))
        status, _, why = self.check("job")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertIn("expired quota window for gone", why)

    def test_another_meters_reading_does_not_retire_a_window(self):
        self.two_windows_of_one_meter(
            gone_reset=NOW - datetime.timedelta(days=14),
            week_when=NOW - datetime.timedelta(minutes=10),
            gone_meter="other")
        status, _, why = self.check("job")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertIn("expired quota window for gone", why)

    def go_pools(self, go_providers, five_reset, week_when,
                 week_providers=("test",)):
        """Pool `one`, OpenCode Go's week of `week_providers` (the job's
        provider), read at `week_when`, and pool `gone`, Go's five-hour
        window of `go_providers`, whose last row resets at `five_reset`
        (None: no row, as before the window's first request)."""
        with open(self.pools, "w", encoding="utf-8") as stream:
            stream.write(
                '[[pool]]\nname = "one"\nkind = "weekly"\n'
                'meter = "opencode_go"\nwindow = "week"\n'
                'providers = %s\ntarget = 95\n'
                '[[pool]]\nname = "gone"\nkind = "session"\n'
                'meter = "opencode_go"\nwindow = "fiveHour"\n'
                'providers = %s\n' % (json.dumps(list(week_providers)),
                                      json.dumps(go_providers)))
        rows = [{"pool": "one", "when": week_when.isoformat(),
                 "resets": RESET.isoformat(), "used_pct": 10}]
        if five_reset is not None:
            read_at = five_reset - datetime.timedelta(hours=1)
            rows.append({"pool": "gone", "when": read_at.isoformat(),
                         "resets": five_reset.isoformat(), "used_pct": 27})
        with open(self.history, "w", encoding="utf-8") as stream:
            json.dump(rows, stream)

    def unbegun_go_window(self, go_providers):
        """go_pools with the week read now and the five-hour window ended
        two days ago, with no request since to begin the next."""
        self.go_pools(go_providers, NOW - datetime.timedelta(days=2), NOW)

    def test_an_unbegun_go_window_is_known_at_zero(self):
        # The OpenCode Go meter reports a five-hour window not begun with
        # no reset, and the dashboard keeps no history row of it: its
        # absence is not a meter that stopped reporting the window
        # (Hamming, F966 B4), and the window is no stale meter either
        # (F1242, formal/admission_reservation_ledger.tla:UnbegunIsKnown):
        # its use is zero until a request begins it, so the job is admitted
        # and charged on a window that ends five hours after it begins.
        self.unbegun_go_window(["test"])
        status, _, why = self.check("job")
        self.assertEqual(status, 0, why)
        charge = self.report()["reservations"]["job"]["charges"]["gone"]
        self.assertEqual(
            admission_reservations.instant(charge["window_end"]),
            NOW + datetime.timedelta(hours=5))

    def test_an_unbegun_go_window_does_not_stop_other_pools(self):
        # F1242: a job that does not draw on Go is admitted while Go's
        # window is expired and unbegun.
        self.unbegun_go_window(["opencode-go"])
        status, _, why = self.check("job")
        self.assertEqual(status, 0, why)
        charges = self.report()["reservations"]["job"]["charges"]
        self.assertEqual(set(charges), {"one"})

    def test_a_go_window_never_begun_is_known_at_zero(self):
        # The history keeps a week of rows, and the dashboard records none
        # of an unbegun window: before the first request, or after a week
        # idle, the five-hour pool has no row while its meter reads the
        # week (F1242).
        self.go_pools(["test"], None, NOW)
        status, _, why = self.check("job")
        self.assertEqual(status, 0, why)
        charge = self.report()["reservations"]["job"]["charges"]["gone"]
        self.assertEqual(
            admission_reservations.instant(charge["window_end"]),
            NOW + datetime.timedelta(hours=5))

    def test_an_unbegun_go_window_of_an_unread_meter_is_stale(self):
        # A five-hour window is known at zero only while its meter reads
        # its other windows: a meter that has read nothing for five hours
        # (a dead poller, a failing credential) is no answer (F1242).
        self.go_pools(["test"], NOW - datetime.timedelta(days=2),
                      NOW - datetime.timedelta(hours=6))
        status, _, why = self.check("job")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertIn("expired quota window for gone", why)

    def test_a_go_window_begun_since_the_meter_was_read_is_stale(self):
        # A request began the five-hour window after the meter's last
        # reading, so the history has no row of it until the next reading:
        # five hours after that reading the window reads as unbegun with no
        # live meter, and a second job is no answer, begun window or not
        # (F1242, formal/admission_reservation_ledger.tla:LazyUnreadRefuses).
        hour = datetime.timedelta(hours=1)
        self.go_pools(["test"], NOW - datetime.timedelta(days=2),
                      NOW - 6 * hour, week_providers=["opencode-go"])
        first = NOW - 5.5 * hour
        self.assertEqual(self.check("first", now=first)[0], 0)
        status, _, why = self.check("second")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertIn("expired quota window for gone", why)

    def test_an_unreadable_row_of_the_meter_is_no_reading(self):
        # The week's only row cannot be read, so the meter is not known to
        # be live; the job draws only the five-hour pool.
        self.go_pools(["test"], NOW - datetime.timedelta(days=2), NOW,
                      week_providers=["opencode-go"])
        with open(self.history, encoding="utf-8") as stream:
            rows = json.load(stream)
        rows[0]["when"] = "not a time"
        with open(self.history, "w", encoding="utf-8") as stream:
            json.dump(rows, stream)
        status, _, why = self.check("job")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertIn("expired quota window for gone", why)

    def test_a_meter_read_only_with_a_corrupt_row_is_not_live(self):
        # The meter's other pool is read as admission reads any pool
        # (readings_at, _reset_readings): a row whose use is not points or
        # with no reset, a valid row beside a corrupt one, and a history
        # element that is no reading leave no reading of it, so the unbegun
        # window is no answer (F1242). The last makes the whole history no
        # answer.
        expired = "expired quota window for gone"
        cases = {"no used_pct": (_drop_use, expired),
                 "used_pct '10'": (_set_use("10"), expired),
                 "used_pct -1": (_set_use(-1), expired),
                 "used_pct true": (_set_use(True), expired),
                 "no resets": (_drop_reset, expired),
                 "resets null": (_null_reset, expired),
                 "no resets beside an older valid row": (
                     _reset_less_beside_an_older_valid_row, expired),
                 "beside an older valid row": (_beside_an_older_valid_row,
                                               expired),
                 "an element that is no reading": (
                     _append_non_reading, "cannot read the history")}
        for number, (name, (corrupt, reason)) in enumerate(cases.items()):
            with self.subTest(name):
                self.go_pools(["test"], NOW - datetime.timedelta(days=2),
                              NOW, week_providers=["opencode-go"])
                with open(self.history, encoding="utf-8") as stream:
                    rows = json.load(stream)
                corrupt(rows)
                with open(self.history, "w", encoding="utf-8") as stream:
                    json.dump(rows, stream)
                status, _, why = self.check("job%d" % number)
                self.assertEqual(status, admission.NOT_CAPACITY)
                self.assertIn(reason, why)

    def test_an_expired_go_week_is_a_stale_meter(self):
        # Only the five-hour window is begun by a request; Go's week
        # always has a reset and a row, so a week reset a week ago is a
        # stale meter (F1242).
        with open(self.pools, "w", encoding="utf-8") as stream:
            stream.write('[[pool]]\nname = "one"\nkind = "weekly"\n'
                         'meter = "opencode_go"\nwindow = "week"\n'
                         'providers = ["test"]\ntarget = 95\n')
        week = datetime.timedelta(days=7)
        self.meter(0, reset=NOW - week, when=NOW - week)
        status, _, why = self.check("expired")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertIn("expired quota window for one", why)

    def test_a_go_window_begun_late_holds_its_charge_to_its_end(self):
        # A request four hours and fifty minutes after the last window's
        # reset begins a window five hours from that request, not one
        # ending five hours after the reset, ten minutes later: its charge
        # still holds a minute after that, before any row of the new
        # window (F1242).
        minute = datetime.timedelta(minutes=1)
        self.go_pools(["test"], NOW - datetime.timedelta(hours=5),
                      NOW - 20 * minute, week_providers=["opencode-go"])
        first = NOW - 10 * minute
        self.assertEqual(self.check("first", bound="60", now=first)[0], 0)
        charge = self.report(first)["reservations"]["first"]["charges"][
            "gone"]
        self.assertEqual(
            admission_reservations.instant(charge["window_end"]),
            first + datetime.timedelta(hours=5))
        status, _, why = self.check("second", bound="60", now=NOW + minute)
        self.assertEqual(status, 1, why)
        self.assertIn("gone shared reservations", why)

    def test_a_reset_of_a_window_of_unknown_length_is_no_answer(self):
        with open(self.pools, "w", encoding="utf-8") as stream:
            stream.write('[[pool]]\nname = "one"\nkind = "monthly"\n'
                         'providers = ["test"]\ntarget = 95\n')
        self.meter(0, reset=NOW, when=NOW - datetime.timedelta(hours=1))
        status, _, why = self.check("expired")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertIn("expired quota window", why)

    def test_boolean_window_lengths_do_not_mean_zero_length(self):
        with open(self.pools, "a", encoding="utf-8") as stream:
            stream.write("window_seconds = false\n")
        status, _, why = self.check("bad-window")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertIn("cannot read the pools file", why)

    def test_unrepresentable_window_lengths_are_no_answer_not_a_crash(self):
        # A length that is not a number of seconds at least 0 (inf, nan,
        # -1) is refused by read_pools as an unreadable pools file; 1e300,
        # a number timedelta cannot hold, passes it and reaches the reset
        # meter's window_length, which must refuse as no answer too
        # (Hamming, F966 S1).
        for seconds in ("1e300", "inf", "nan", "-1"):
            with self.subTest(seconds=seconds):
                with open(self.pools, "w", encoding="utf-8") as stream:
                    stream.write('[[pool]]\nname = "one"\nkind = "weekly"\n'
                                 'providers = ["test"]\ntarget = 95\n'
                                 'window_seconds = %s\n' % seconds)
                self.meter(0, reset=NOW - datetime.timedelta(hours=1),
                           when=NOW - datetime.timedelta(hours=2))
                status, _, _ = self.check("bad-window")
                self.assertEqual(status, admission.NOT_CAPACITY)

    def test_a_metered_session_pool_cannot_silently_skip_reservations(self):
        with open(self.pools, "w", encoding="utf-8") as stream:
            stream.write('[[pool]]\nname = "session"\nkind = "session"\n'
                         'providers = ["test"]\nmeter = "backing"\n')
        status, _, why = self.check("no-window")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertIn("no quota window", why)

    def test_invalid_envelopes_do_not_make_exempt_jobs_free(self):
        for bound in ("nan", "inf", "-1"):
            with self.subTest(bound=bound):
                self.assertEqual(self.check(bound, bound)[0],
                                 admission.NOT_CAPACITY)
        self.assertEqual(self.report()["reservations"], {})

    def test_refusal_by_a_second_pool_leaves_no_partial_reservation(self):
        with open(self.pools, "a", encoding="utf-8") as stream:
            stream.write('[[pool]]\nname = "two"\nkind = "weekly"\n'
                         'providers = ["test"]\ntarget = 95\n')
        with open(self.history, encoding="utf-8") as stream:
            rows = json.load(stream)
        rows.append(dict(rows[0], pool="two", used_pct=94))
        with open(self.history, "w", encoding="utf-8") as stream:
            json.dump(rows, stream)
        self.assertEqual(self.check("both")[0], 1)
        self.assertEqual(self.report()["reservations"], {})

    def test_every_charged_pool_gets_its_own_window(self):
        with open(self.pools, "a", encoding="utf-8") as stream:
            stream.write('[[pool]]\nname = "two"\nkind = "weekly"\n'
                         'providers = ["test"]\ntarget = 95\n')
        with open(self.history, encoding="utf-8") as stream:
            rows = json.load(stream)
        end = RESET + datetime.timedelta(hours=1)
        rows.append(dict(rows[0], pool="two", resets=end.isoformat()))
        with open(self.history, "w", encoding="utf-8") as stream:
            json.dump(rows, stream)
        self.assertEqual(self.check("both")[0], 0)
        charges = self.report(RESET)["reservations"]["both"]["charges"]
        self.assertEqual(set(charges), {"two"})

    def test_a_corrupt_ledger_is_no_answer_not_an_empty_budget(self):
        with open(self.ledger, "w", encoding="utf-8") as stream:
            stream.write('{"version": 1, "reservations": []}')
        status, _, why = self.check("corrupt")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertIn("invalid reservation ledger", why)

    def test_a_ledger_time_that_is_not_text_is_no_answer(self):
        entry = {"owner": "o", "provider": "p",
                 "created_at": NOW.isoformat(),
                 "charges": {"one": {"points": 1,
                                     "window_end": RESET.isoformat()}}}
        meter = {"used_pct": 1, "when": NOW.isoformat(),
                 "resets": RESET.isoformat()}
        for broken in (
                {"reservations": {"r": dict(entry, completed_at=5)}},
                {"reservations": {"r": dict(entry, charges={
                    "one": {"points": 1, "window_end": 5}})}},
                {"meters": {"one": dict(meter, when=5)}},
                {"meters": {"one": dict(meter, resets=5)}}):
            body = dict({"version": 1, "reservations": {}, "breaches": {}},
                        **broken)
            with open(self.ledger, "w", encoding="utf-8") as stream:
                json.dump(body, stream)
            status, out, why = self.check("corrupt")
            self.assertEqual(status, admission.NOT_CAPACITY, broken)
            self.assertNotIn("admitted:", out)
            self.assertIn("no answer", why, broken)

    def test_a_write_failure_never_reports_a_successful_dispatch(self):
        with mock.patch.object(admission_reservations.os, "replace",
                               side_effect=OSError("disk")):
            status, out, why = self.check("disk")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertNotIn("admitted:", out)
        self.assertIn("no answer", why)


def at(minutes):
    return NOW + datetime.timedelta(minutes=minutes)


class ChainFundingTest(unittest.TestCase):
    """Main (on the claude provider's "cmax") dispatches through Brooks (on
    "max") and Gray (on "plus") to workers on "w"; two of Gray's worker
    launches wait. Each level reserves its
    measured tokens per job at its live seat's rate (Main 392-393,
    formal/admission_chain_reference.tla)."""

    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.root = root.name
        path = self.path
        self.pools(1)
        self.meter(90)
        sessions = path("sessions")
        os.makedirs(sessions)
        self.brooks = os.path.join(sessions, "foreman-15.session.json")
        self.gray = os.path.join(sessions, "foreman-17.session.json")
        for state, model in ((self.brooks, "coord/top"),
                             (self.gray, "sub/model")):
            with open(state, "w", encoding="utf-8") as stream:
                json.dump({"model": model, "backend": "opencode"}, stream)
        with open(path("efforts.md"), "w", encoding="utf-8") as stream:
            stream.write("| product | Brooks (foreman-15) |\n"
                         "| durability | Gray (foreman-17; sub-foreman of "
                         "Brooks) |\n")
        deferred = path("deferred")
        os.makedirs(deferred)
        for index in range(2):
            with open(os.path.join(deferred, "dl-%d.json" % index), "w",
                      encoding="utf-8") as stream:
                json.dump({"id": "dl-%d" % index, "since": index,
                           "argv": ["--model", "worker/m", "--single"],
                           "env": {"DCFS_DISPATCHER_STATE": self.gray}},
                          stream)
        with open(path("measurements.json"), "w", encoding="utf-8") as stream:
            json.dump({"version": 1, "samples": [], "rates": {
                pool: {"points_per_read": 1e-6}
                for pool in ("max", "plus", "w", "cmax")},
                "funding": {"chain": {
                    "main": {"tokens_per_job": 1e6},
                    "brooks": {"tokens_per_job": 1e6},
                    "gray": {"tokens_per_job": 1e6}},
                    "samples": [{"model": "worker/m",
                                 "worker_costs": {"w": 1},
                                 "worker_service_seconds": 60}]}}, stream)

    def path(self, name):
        return os.path.join(self.root, name)

    def pools(self, slots):
        """`slots` is the worker pool's concurrency; None is a metered pool
        with no slot limit."""
        with open(self.path("pools.toml"), "w", encoding="utf-8") as stream:
            for name, provider in (("max", "coord"), ("plus", "sub"),
                                   ("w", "worker"), ("cmax", "claude")):
                stream.write('[[pool]]\nname = "%s"\nkind = "weekly"\n'
                             'providers = ["%s"]\ntarget = 95\n'
                             % (name, provider))
                if name == "w" and slots is not None:
                    stream.write("concurrency = %d\n" % slots)

    def meter(self, used):
        with open(self.path("history.json"), "w", encoding="utf-8") as stream:
            json.dump([{"pool": pool, "when": NOW.isoformat(),
                        "resets": RESET.isoformat(),
                        "used_pct": used if pool == "max" else 0}
                       for pool in ("max", "plus", "w", "cmax")], stream)

    def check(self, bound, state=None, chain=True, key="job",
              model="coord/other"):
        out, err = io.StringIO(), io.StringIO()
        argv = ["check", "--model", model, "--priority", "1",
                "--pools", self.path("pools.toml"),
                "--history", self.path("history.json"),
                "--reservations", self.path("reservations.json"),
                "--availability", self.path("marks.json"),
                "--reservation-id", key, "--cost-bound-points", str(bound),
                "--cost-measurements", self.path("measurements.json"),
                "--now", NOW.isoformat()]
        if chain:
            argv += ["--chain-from", self.path("sessions"),
                     "--efforts", self.path("efforts.md"),
                     "--deferred-launches", self.path("deferred")]
        if state:
            argv += ["--session-state", state]
        status = admission.main(argv, out, err)
        return status, err.getvalue()

    def report(self):
        out = io.StringIO()
        admission.main(["reservation-report", "--reservations",
                        self.path("reservations.json"),
                        "--now", NOW.isoformat()], out, io.StringIO())
        return json.loads(out.getvalue())

    def test_without_chain_inputs_the_same_work_is_admitted(self):
        # The control of the next test: only the chain's hold refuses it.
        self.assertEqual(self.check(4, chain=False)[0], 0)

    def test_other_work_cannot_take_the_top_levels_reservation(self):
        status, why = self.check(4)
        self.assertEqual(status, 1)
        self.assertIn("brooks", why)
        self.assertEqual(self.check(3, key="fits")[0], 0)

    def test_k_slot_and_metered_leaf_routes_are_funded_too(self):
        # Main 397: Ollama (three slots) and metered pools are live routes.
        for slots in (3, None):
            with self.subTest(slots=slots):
                self.pools(slots)
                if os.path.exists(self.path("reservations.json")):
                    os.remove(self.path("reservations.json"))
                status, why = self.check(4)
                self.assertEqual(status, 1)
                self.assertIn("brooks", why)

    def test_main_holds_its_seat_for_every_chain(self):
        # Main 400: Main is every chain's root, seated on the claude
        # provider; its two jobs' cost is held from other claude work.
        status, why = self.check(94, model="claude")
        self.assertEqual(status, 1)
        self.assertIn("main", why)
        self.assertEqual(self.check(93, model="claude", key="fits")[0], 0)

    def test_chains_are_funded_in_the_order_their_launches_start(self):
        # Hamming 402: a class 3 chain whose name sorts first must not take
        # Brooks's last point from Gray's class 1 chain; the deferred sweep
        # starts launches by class, then oldest first.
        with open(self.path("efforts.md"), "a", encoding="utf-8") as stream:
            stream.write("| other | Abbe (foreman-31; sub-foreman of "
                         "Brooks) |\n")
        abbe = os.path.join(self.path("sessions"), "foreman-31.session.json")
        with open(abbe, "w", encoding="utf-8") as stream:
            json.dump({"model": "sub/model", "backend": "opencode"}, stream)
        for index in range(2):
            name = os.path.join(self.path("deferred"), "dl-%d.json" % index)
            with open(name, encoding="utf-8") as stream:
                record = json.load(stream)
            record["env"]["DCFS_COORDINATOR"] = "Gray"
            with open(name, "w", encoding="utf-8") as stream:
                json.dump(record, stream)
            with open(os.path.join(self.path("deferred"), "dl-a%d.json"
                                   % index), "w", encoding="utf-8") as stream:
                json.dump({"id": "dl-a%d" % index, "since": index,
                           "argv": ["--model", "worker/m", "--single"],
                           "env": {"DCFS_DISPATCHER_STATE": abbe,
                                   "DCFS_COORDINATOR": "Lamport"}}, stream)
        with open(self.path("measurements.json"), encoding="utf-8") as stream:
            body = json.load(stream)
        body["funding"]["chain"]["abbe"] = {"tokens_per_job": 1e6}
        with open(self.path("measurements.json"), "w",
                  encoding="utf-8") as stream:
            json.dump(body, stream)
        self.meter(94)
        self.check(1)
        stranded = {(event["reservation"], event["reachable_jobs"])
                    for event in self.report()["breaches"]
                    if event.get("kind") == "stranded quota"
                    and event["owner"] == "brooks"}
        self.assertEqual(stranded, {("chain:gray:worker/m", 1),
                                    ("chain:abbe:worker/m", 0)})

    def test_a_roster_with_no_chain_is_reported_not_refused(self):
        with open(self.path("efforts.md"), "w", encoding="utf-8") as stream:
            stream.write("| durability | Gray (foreman-17; sub-foreman of "
                         "Nobody) |\n")
        self.assertEqual(self.check(4)[0], 0)
        unknown = [event for event in self.report()["breaches"]
                   if event.get("kind") == "funding unknown"]
        self.assertEqual([(event["chain"], event["reason"])
                          for event in unknown],
                         [(["gray"], "no dispatch chain above gray")])

    def test_unknown_dependent_supply_is_reported_and_holds_nothing(self):
        # Main 397: a k-slot route with no measured job duration stays
        # unknown: no reservation, and a durable event says why.
        self.pools(3)
        with open(self.path("measurements.json"), encoding="utf-8") as stream:
            body = json.load(stream)
        del body["funding"]["samples"][0]["worker_service_seconds"]
        with open(self.path("measurements.json"), "w",
                  encoding="utf-8") as stream:
            json.dump(body, stream)
        self.assertEqual(self.check(4)[0], 0)
        unknown = [event for event in self.report()["breaches"]
                   if event.get("kind") == "funding unknown"]
        self.assertEqual([(event["owner"], event["chain"], event["reservation"])
                          for event in unknown],
                         [("gray", ["gray", "brooks", "main"],
                           "chain:gray:worker/m")])
        self.assertIn("unknown dependent supply: missing positive worker "
                      "service envelope", unknown[0]["reason"])

    def test_the_reserving_coordinator_spends_its_own_reservation(self):
        self.assertEqual(self.check(4, state=self.brooks)[0], 0)

    def test_a_binding_level_is_reported_as_stranding_supply(self):
        self.meter(94)
        self.assertEqual(self.check(1)[0], 1)
        stranded = [event for event in self.report()["breaches"]
                    if event.get("kind") == "stranded quota"]
        self.assertEqual([(event["owner"], event["pool"],
                           event["stranded_jobs"]) for event in stranded],
                         [("brooks", "max", 1)])


class TwoModelJobTest(unittest.TestCase):
    """A job of two models is one entry priced per pool
    (docs/plan/notes/f1100-waiting-set.md, "A job of two models").

    formal/MC_admission_waiting_set_tokens.tla:CellCostByPool costs the
    large entry 3 on pA and 1 on pB; the known bug onePrice charges every
    pool one cost. Here pool pa's bound is 3 and pb's is 1."""

    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.root = root.name
        self.pools = os.path.join(self.root, "pools.toml")
        self.history = os.path.join(self.root, "history.json")
        self.ledger = os.path.join(self.root, "reservations.json")
        self.marks = os.path.join(self.root, "marks.json")
        self.measurements = os.path.join(self.root, "measurements.json")
        self.write_pools({"pa": 3, "pb": 1})
        self.meter(50)

    def write_pools(self, bounds):
        """Pools pa and pb, each its `bounds` entry's whole-job bound, or
        none where it is None."""
        with open(self.pools, "w", encoding="utf-8") as stream:
            for name, bound in bounds.items():
                stream.write(
                    '[[pool]]\nname = "%s"\nkind = "weekly"\n'
                    'providers = ["%s"]\ntarget = 95\n' % (name, name))
                if bound is not None:
                    stream.write("job_cost_bound_points = %d\n" % bound)

    def measured(self, points):
        """The measured maximum of a job on each pool, by pool name."""
        with open(self.measurements, "w", encoding="utf-8") as stream:
            json.dump({"version": 1, "samples": [
                {"pool": pool, "job_kind": "job", "points": value,
                 "source": "synthetic dashboard sample",
                 "observed_at": NOW.isoformat(), "read_at": NOW.isoformat()}
                for pool, value in points.items()]}, stream)

    def mark(self, *models):
        with open(self.marks, "w", encoding="utf-8") as stream:
            json.dump({"marks": {model: {"until": None,
                                         "reason": "rate limited"}
                                 for model in models}}, stream)

    def meter(self, pa_used):
        with open(self.history, "w", encoding="utf-8") as stream:
            json.dump([{"pool": name, "when": NOW.isoformat(),
                        "resets": RESET.isoformat(), "used_pct": used}
                       for name, used in (("pa", pa_used), ("pb", 50))],
                      stream)

    def check(self, *models, extra=()):
        out, err = io.StringIO(), io.StringIO()
        argv = ["check", "--priority", "1", "--pools", self.pools,
                "--history", self.history, "--reservations", self.ledger,
                "--availability", self.marks,
                "--api-ledger", os.path.join(self.root, "api-ledger.json"),
                "--reservation-id", "job", "--now", NOW.isoformat(), *extra]
        for model in models:
            argv += ["--model", model]
        status = admission.main(argv, out, err)
        return status, out.getvalue(), err.getvalue()

    def charges(self):
        body = admission_reservations.read(self.ledger).body
        return {pool: charge["points"] for pool, charge in
                body["reservations"]["job"]["charges"].items()}

    def reservation(self):
        return admission_reservations.read(self.ledger).body[
            "reservations"]["job"]

    def test_a_job_of_two_models_is_one_reservation_priced_per_pool(self):
        status, out, err = self.check("pa/worker", "pb/review")
        self.assertEqual((status, err), (0, ""))
        self.assertEqual(out.splitlines(), [
            "admitted: pa/worker", "admitted: pb/review", "reservation: job"])
        self.assertEqual(self.charges(), {"pa": 3, "pb": 1})

    def test_a_pool_both_models_draw_is_charged_both_bounds(self):
        # One reservation charges pa for two models and pb for one, which
        # a check per model, or one price per job (onePrice), does not.
        status, out, err = self.check("pa/worker", "pa/review", "pb/x")
        self.assertEqual((status, err), (0, ""))
        self.assertEqual(out.splitlines(), [
            "admitted: pa/worker", "admitted: pa/review", "admitted: pb/x",
            "reservation: job"])
        self.assertEqual(self.charges(), {"pa": 6, "pb": 1})
        # The owner is the sorted models, the provider the sorted set of
        # their providers, and a pool two models draw says so.
        reservation = self.reservation()
        self.assertEqual((reservation["owner"], reservation["provider"]),
                         ("pa/review,pa/worker,pb/x", "pa,pb"))
        sources = reservation["cost_sources"]
        self.assertEqual((sources["pa"]["points"], sources["pa"]["models"]),
                         (6, 2))
        self.assertNotIn("models", sources["pb"])

    def test_a_pool_both_models_draw_is_charged_twice_its_measurement(self):
        self.write_pools({"pa": None, "pb": None})
        self.measured({"pa": 2, "pb": 1})
        status, _, err = self.check(
            "pa/worker", "pa/review", "pb/x",
            extra=("--cost-measurements", self.measurements))
        self.assertEqual((status, err), (0, ""))
        self.assertEqual(self.charges(), {"pa": 4, "pb": 1})
        sources = self.reservation()["cost_sources"]
        self.assertEqual(
            (sources["pa"]["kind"], sources["pa"]["points"],
             sources["pa"]["models"]), ("measured maximum", 4, 2))
        self.assertNotIn("models", sources["pb"])

    def test_a_supplied_bound_is_the_whole_jobs_on_every_pool(self):
        status, _, err = self.check("pa/worker", "pa/review", "pb/x",
                                    extra=("--cost-bound-points", "2"))
        self.assertEqual((status, err), (0, ""))
        self.assertEqual(self.charges(), {"pa": 2, "pb": 2})
        self.assertNotIn("models", self.reservation()["cost_sources"]["pa"])

    def test_a_retry_keeps_its_first_charged_total(self):
        # A retry of the same work keeps its first cost after the
        # measurement moves; the total is not scaled again (not pa 12),
        # and its models' order is not part of the work's identity.
        self.write_pools({"pa": None, "pb": None})
        self.measured({"pa": 3, "pb": 1})
        evidence = ("--cost-measurements", self.measurements)
        self.assertEqual(self.check("pa/worker", "pa/review", "pb/x",
                                    extra=evidence)[:2],
                         (0, "admitted: pa/worker\nadmitted: pa/review\n"
                             "admitted: pb/x\nreservation: job\n"))
        self.measured({"pa": 5, "pb": 2})
        for models in (("pa/worker", "pa/review", "pb/x"),
                       ("pb/x", "pa/review", "pa/worker")):
            with self.subTest(models=models):
                status, _, err = self.check(*models, extra=evidence)
                self.assertEqual((status, err), (0, ""))
                self.assertEqual(self.charges(), {"pa": 6, "pb": 1})

    def test_a_mark_on_any_model_refuses_the_job(self):
        for marked in ("pa/worker", "pb/review"):
            with self.subTest(marked=marked):
                self.mark(marked)
                status, out, err = self.check("pa/worker", "pb/review")
                self.assertEqual((status, out), (1, ""))
                self.assertIn(marked + " is marked exhausted", err)
                self.assertFalse(os.path.exists(self.ledger))

    def test_a_job_whose_models_are_all_marked_waits_on_one_line(self):
        # Each model's mark is a reason; the entry's reason joins them
        # into one line, so `waiting` lists the entry on one line and the
        # join says it waits on one line.
        models = ("pb/review", "pa/worker")
        self.mark(*models)
        reason = "; ".join(
            admission.mark_refusal(model, self.marks, False, NOW)
            for model in models)
        status, out, err = self.check(*models, extra=("--join-set",))
        self.assertEqual((status, out), (1, ""))
        self.assertEqual(err.splitlines(),
                         ["admission: waiting as entry job: " + reason])
        waiting = admission_reservations.read(self.ledger).waiting()
        self.assertEqual(sorted(waiting["job"]["pools"]), ["pa", "pb"])
        out, err = io.StringIO(), io.StringIO()
        status = admission.main(["waiting", "--reservations", self.ledger,
                                 "--now", NOW.isoformat()], out, err)
        self.assertEqual((status, err.getvalue()), (0, ""))
        self.assertEqual(out.getvalue().splitlines(),
                         ["waiting: job (launch): " + reason])

    def test_a_waiting_entry_judged_again_keeps_the_jobs_identity(self):
        # Judged again while its models are all marked, the entry carries
        # the job's provider identity, the sorted set of its providers,
        # and its owner, the sorted models, whatever their order.
        self.mark("pb/review", "pa/worker")
        status, _, _ = self.check("pb/review", "pa/worker",
                                  extra=("--join-set",))
        self.assertEqual(status, 1)
        entry = admission_reservations.read(self.ledger).waiting()["job"]
        context = admission._waiting_context("job", entry, NOW,
                                             io.StringIO())
        self.assertEqual(context["provider"], "pa,pb")
        self.assertEqual(context["owner"], "pa/worker,pb/review")
        self.assertEqual(entry["owner"], "pa/worker,pb/review")

    def test_a_no_answer_is_not_hidden_by_a_mark(self):
        # An api/ model of no pool is no answer; a mark on the job's other
        # model, whatever the order, must not make the job wait.
        self.mark("pa/worker")
        for models in (("pa/worker", "api/x"), ("api/x", "pa/worker")):
            with self.subTest(models=models):
                status, _, err = self.check(*models)
                self.assertEqual(status, admission.NOT_CAPACITY)
                self.assertIn("api/x matches no pool", err)
                self.assertIn("pa/worker is marked exhausted", err)
                status, _, err = self.check(*models, extra=("--join-set",))
                self.assertEqual(status, admission.NOT_CAPACITY, err)
                self.assertEqual(
                    admission_reservations.read(self.ledger).waiting(), {})

    def test_unreadable_marks_are_no_answer_said_once(self):
        with open(self.marks, "w", encoding="utf-8") as stream:
            stream.write("{not json")
        status, out, err = self.check("pa/worker", "pb/review")
        self.assertEqual((status, out), (admission.NOT_CAPACITY, ""))
        self.assertEqual(err.count("cannot read the marks"), 1, err)

    def test_a_model_named_twice_is_one_model(self):
        for extra in ((), ("--join-set",)):
            with self.subTest(extra=extra):
                if os.path.exists(self.ledger):
                    os.remove(self.ledger)
                status, out, err = self.check("pa/worker", "pa/worker",
                                              extra=extra)
                self.assertEqual((status, err), (0, ""))
                self.assertEqual(out.splitlines(),
                                 ["admitted: pa/worker", "reservation: job"])
                self.assertEqual(self.charges(), {"pa": 3})

    def test_a_refused_job_of_two_models_waits_as_one_entry(self):
        # pa at 93 leaves no room for 3 under its target of 95.
        self.meter(93)
        status, _, err = self.check("pa/worker", "pb/review",
                                    extra=("--join-set",))
        self.assertEqual(status, 1)
        self.assertIn("waiting as entry job", err)
        waiting = admission_reservations.read(self.ledger).waiting()
        self.assertEqual(list(waiting), ["job"])
        self.assertEqual(sorted(waiting["job"]["pools"]), ["pa", "pb"])


LAUNCH = {"argv": ["python3", "-I", "tools/agents/foreman.py", "F1", "29",
                   "branch", "prompt.md"],
          "cwd": "/lanes/lane-29", "notify": ["tell", "Main"],
          "env": {"DCFS_COORDINATOR": "Erlang",
                  "DCFS_DISPATCHER": "0f8c2d4e-session",
                  "DCFS_DISPATCHER_STATE": "/state/dispatcher.json",
                  "DCFS_WORK_CLAIMS": '[{"owner": "F1", "priority": 1}]'},
          "step": "F1", "parent": None, "sources": {"pa/worker": "chain"}}


class LaunchTest(unittest.TestCase):
    """A waiting launch carries what its starter needs to start it
    (docs/plan/notes/f1100-waiting-set.md, "What deferred_launch.py
    becomes"): the launch object, on its entry and on its reservation."""

    setUp = TwoModelJobTest.setUp
    write_pools = TwoModelJobTest.write_pools
    meter = TwoModelJobTest.meter
    check = TwoModelJobTest.check

    @staticmethod
    def empty():
        return admission_reservations.Ledger({
            "version": 1, "reservations": {}, "breaches": {}})

    @staticmethod
    def join(ledger, kind="launch", launch=None):
        ledger.join("a", "owner", kind, ["one"],
                    ["check", "--reservation-id", "a"], NOW, launch=launch)

    @staticmethod
    def reserve(ledger):
        ledger.reserve("a", "owner", "test", {}, NOW,
                       holder={"pid": 123, "start_time": "100"})

    def test_a_joined_launch_is_kept_on_its_entry_and_its_reservation(self):
        for launch in (LAUNCH, dict(LAUNCH, sources=None)):
            with self.subTest(sources=launch["sources"]):
                ledger = self.empty()
                self.join(ledger, launch=launch)
                self.assertEqual(ledger.waiting()["a"]["launch"], launch)
                admission_reservations.write(self.ledger, ledger.body)
                ledger = admission_reservations.read(self.ledger)
                self.assertEqual(ledger.waiting()["a"]["launch"], launch)
                self.reserve(ledger)
                admission_reservations.write(self.ledger, ledger.body)
                body = admission_reservations.read(self.ledger).body
                self.assertEqual(body["reservations"]["a"]["launch"], launch)

    def test_a_reservation_of_no_pool_keeps_its_launch_until_it_ends(self):
        # A model of no pool is admitted with no slot and no charge, and
        # its reservation still carries its holder and launch: a starter
        # claims it, and only a withdraw, a failure or completion ends it.
        holder = {"pid": 123, "start_time": "100"}
        for end in ("withdraw", "claim", "fail", "complete"):
            with self.subTest(end=end):
                ledger = self.empty()
                ledger.join("a", "owner", "launch", [],
                            ["check", "--reservation-id", "a"], NOW,
                            launch=LAUNCH)
                ledger.reserve("a", "owner", "test", {}, NOW, holder=holder)
                entry = ledger.body["reservations"].get("a", {})
                self.assertEqual(
                    (entry.get("slot_pools"), entry.get("launch")),
                    ([], LAUNCH))
                if end == "withdraw":
                    self.assertEqual(ledger.withdraw("a", holder), "removed")
                elif end == "claim":
                    ledger.unclaim("a")
                    self.assertEqual(ledger.claim(holder), ["a"])
                    continue
                elif end == "fail":
                    ledger.fail("a")
                else:
                    ledger.complete("a", NOW)
                    ledger.reconcile(NOW)
                self.assertNotIn("a", ledger.body["reservations"])

    def test_an_invalid_launch_is_refused(self):
        env = LAUNCH["env"]
        bad = {
            "not an object": [],
            "a field missing": {k: v for k, v in LAUNCH.items()
                                if k != "cwd"},
            "an unknown field": dict(LAUNCH, extra=1),
            "an empty argv": dict(LAUNCH, argv=[]),
            "an argv of a number": dict(LAUNCH, argv=["python3", 1]),
            "a cwd of a number": dict(LAUNCH, cwd=1),
            "a relative cwd": dict(LAUNCH, cwd="lanes/lane-29"),
            "a notify of a string": dict(LAUNCH, notify="tell Main"),
            "an env of a list": dict(LAUNCH, env=["DCFS_COORDINATOR"]),
            "an env name outside the five": dict(
                LAUNCH, env={"ANTHROPIC_API_KEY": "secret"}),
            "an env value of a number": dict(
                LAUNCH, env={"DCFS_COORDINATOR": 1}),
            "a relative dispatcher state": dict(LAUNCH, env=dict(
                env, DCFS_DISPATCHER_STATE="state/dispatcher.json")),
            "an empty dispatcher state": dict(LAUNCH, env=dict(
                env, DCFS_DISPATCHER_STATE="")),
            "work claims that are not JSON": dict(LAUNCH, env=dict(
                env, DCFS_WORK_CLAIMS="[{owner: F1}")),
            "a step of a number": dict(LAUNCH, step=1),
            "a parent of a list": dict(LAUNCH, parent=["F1"]),
            "sources of a string": dict(LAUNCH, sources="chain"),
            "an unknown source": dict(LAUNCH, sources={"pa/worker": "x"}),
        }
        for case, launch in bad.items():
            with self.subTest(case=case):
                with self.assertRaisesRegex(ValueError, "invalid launch"):
                    self.join(self.empty(), launch=launch)
                ledger = self.empty()
                self.join(ledger)
                ledger.body["waiting"]["a"]["launch"] = launch
                with self.assertRaisesRegex(ValueError, "invalid launch"):
                    admission_reservations.Ledger(ledger.body)
        with self.assertRaisesRegex(ValueError, "invalid launch"):
            self.join(self.empty(), kind="turn", launch=LAUNCH)
        ledger = self.empty()
        self.join(ledger, kind="turn")
        ledger.body["waiting"]["a"]["launch"] = LAUNCH
        with self.assertRaisesRegex(ValueError, "invalid launch"):
            admission_reservations.Ledger(ledger.body)

    def test_a_reservation_with_an_invalid_launch_is_refused(self):
        def bad_env(entry):
            entry["launch"] = dict(LAUNCH, env={"HOME": "/root"})

        def turn(entry):
            entry["kind"] = "turn"

        def no_kind(entry):
            for field in ("kind", "slot_pools", "holder"):
                del entry[field]

        for spoil in (bad_env, turn, no_kind):
            with self.subTest(spoil=spoil.__name__):
                ledger = self.empty()
                self.join(ledger, launch=LAUNCH)
                self.reserve(ledger)
                spoil(ledger.body["reservations"]["a"])
                with self.assertRaisesRegex(ValueError, "invalid launch"):
                    admission_reservations.Ledger(ledger.body)

    def test_a_rejoin_never_drops_a_launch(self):
        # formal/admission_waiting_set.tla:Request joins only an absent
        # entry, so the model has no rejoin of a launch; the code refuses
        # one that would lose the launch object.
        for kind in ("launch", "turn"):
            with self.subTest(kind=kind):
                ledger = self.empty()
                self.join(ledger, launch=LAUNCH)
                with self.assertRaisesRegex(ValueError, "drop the launch"):
                    self.join(ledger, kind=kind)
                self.assertEqual(ledger.waiting()["a"]["launch"], LAUNCH)
        ledger = self.empty()
        self.join(ledger, launch=LAUNCH)
        later = dict(LAUNCH, notify=["tell", "Hamming"])
        self.join(ledger, launch=later)
        self.assertEqual(ledger.waiting()["a"]["launch"], later)

    def test_the_launch_env_is_the_launchers_five_names_and_no_secret(self):
        # A launch's env is kept in a plain file, so it holds only the
        # five names a re-run needs to wake its launcher, and none of them
        # may name a credential.
        names = admission_reservations.LAUNCH_ENV
        self.assertEqual(names, deferred_launch.LAUNCHER_ENV)
        self.assertEqual(len(names), 5)
        for name in names:
            with self.subTest(name=name):
                lower = name.lower()
                self.assertFalse(
                    lower.endswith(("_key", "_token")) or "cookie" in lower
                    or "auth" in lower, name)

    def test_a_check_joins_its_launch_and_does_not_store_it_in_argv(self):
        for flags in (("--launch", json.dumps(LAUNCH)),
                      ("--launch=" + json.dumps(LAUNCH),)):
            with self.subTest(flags=flags[0][:9]):
                if os.path.exists(self.ledger):
                    os.remove(self.ledger)
                self.meter(93)
                status, _, err = self.check(
                    "pa/worker", extra=("--join-set", *flags))
                self.assertEqual(status, 1, err)
                entry = admission_reservations.read(
                    self.ledger).waiting()["job"]
                self.assertEqual(entry["launch"], LAUNCH)
                self.assertFalse(
                    [arg for arg in entry["argv"]
                     if arg.startswith("--launch")], entry["argv"])
                # The decision that admits it hands the launch to its
                # reservation.
                self.meter(50)
                status = admission.main(
                    ["decide", "--reservations", self.ledger, "--now",
                     NOW.isoformat()], io.StringIO(), io.StringIO())
                self.assertEqual(status, 0)
                body = admission_reservations.read(self.ledger).body
                self.assertEqual(body["reservations"]["job"]["launch"],
                                 LAUNCH)

    def test_a_check_that_rejoins_without_its_launch_is_no_answer(self):
        self.meter(93)
        status, _, err = self.check(
            "pa/worker", extra=("--join-set", "--launch", json.dumps(LAUNCH)))
        self.assertEqual(status, 1, err)
        status, out, err = self.check("pa/worker", extra=("--join-set",))
        self.assertEqual((status, out), (admission.NOT_CAPACITY, ""))
        self.assertIn("job", err)
        self.assertIn("drop the launch", err)
        entry = admission_reservations.read(self.ledger).waiting()["job"]
        self.assertEqual(entry["launch"], LAUNCH)

    def test_a_launch_that_is_not_a_launch_object_is_no_answer(self):
        launches = {"not JSON": "{not json", "null": "null",
                    "an invalid object": json.dumps(dict(LAUNCH, cwd="x"))}
        for join in ((), ("--join-set",)):
            for case, launch in launches.items():
                with self.subTest(join=join, case=case):
                    if os.path.exists(self.ledger):
                        os.remove(self.ledger)
                    status, out, err = self.check(
                        "pa/worker", extra=(*join, "--launch", launch))
                    self.assertEqual((status, out),
                                     (admission.NOT_CAPACITY, ""))
                    self.assertIn("--launch", err)
                    self.assertFalse(os.path.exists(self.ledger))

    def test_a_launch_needs_a_join(self):
        status, out, err = self.check(
            "pa/worker", extra=("--launch", json.dumps(LAUNCH)))
        self.assertEqual((status, out), (admission.NOT_CAPACITY, ""))
        self.assertIn("--launch needs --join-set", err)
        self.assertFalse(os.path.exists(self.ledger))


class LedgerRetentionTest(unittest.TestCase):
    """Hamming 402: the ledger is rewritten under its lock at every check,
    so its events cannot accumulate without bound."""

    def test_an_event_a_week_unseen_and_unheld_is_dropped(self):
        ledger = admission_reservations.Ledger({
            "version": 1, "reservations": {}, "breaches": {}})
        month = (NOW + datetime.timedelta(days=30)).isoformat()
        ledger.reserve("held", "owner", "provider", {
            "monthly": {"points": 2, "window_end": month}}, NOW)
        ledger.cost_unbounded("old", "pool", "owner", "provider", "job",
                              NOW, "no envelope")
        later = NOW + datetime.timedelta(days=7)
        ledger.reconcile(later)
        ledger.cost_unbounded("recent", "pool", "owner", "provider", "job",
                              later, "no envelope")
        ledger.reconcile(later + datetime.timedelta(seconds=1))
        kept = sorted((event["kind"], event["reservation"])
                      for event in ledger.body["breaches"].values())
        # The held monthly charge keeps its uncertain-coverage event.
        self.assertEqual(kept, [("cost unbounded", "recent"),
                                ("coverage uncertain", "held")])

    def test_an_event_held_over_a_week_is_kept_a_week_after_release(self):
        # Hamming 413: retention runs from the event's last sighting while
        # its reservation was held, not from its first.
        ledger = admission_reservations.Ledger({
            "version": 1, "reservations": {}, "breaches": {}})
        month = NOW + datetime.timedelta(days=30)
        ledger.reserve("held", "owner", "provider", {
            "monthly": {"points": 2, "window_end": month.isoformat()}}, NOW)
        ledger.reconcile(NOW)
        ledger.reconcile(month - datetime.timedelta(seconds=1))
        ledger.reconcile(month)
        kept = [(event["kind"], event["reservation"])
                for event in ledger.body["breaches"].values()]
        self.assertEqual(kept, [("coverage uncertain", "held")])
        ledger.reconcile(month + datetime.timedelta(days=7))
        self.assertEqual(ledger.body["breaches"], {})

    def test_a_last_sighting_that_is_not_a_time_is_a_corrupt_ledger(self):
        event = {"kind": "coverage uncertain", "provider": "p",
                 "reservation": "r", "pool": "pool", "owner": "o",
                 "created_at": NOW.isoformat(), "when": NOW.isoformat(),
                 "age_seconds": 0, "seen": 5}
        with self.assertRaises(ValueError):
            admission_reservations.Ledger({
                "version": 1, "reservations": {}, "breaches": {"e": event}})


class MeasuredCoverageTest(unittest.TestCase):
    def test_completion_cli_records_an_end_and_keeps_uncertain_spend(self):
        with tempfile.TemporaryDirectory() as root:
            path = os.path.join(root, "reservations.json")
            admission_reservations.write(path, self.ledger().body)
            error = io.StringIO()
            status = admission.main(["reservation-complete", "--reservation-id",
                "turn", "--reservations", path, "--now", NOW.isoformat()],
                io.StringIO(), error)
            self.assertEqual((status, error.getvalue()), (0, ""))
            with admission_reservations.transaction(path) as ledger:
                self.assertEqual(ledger.body["reservations"]["turn"][
                    "completed_at"], NOW.isoformat())
                self.assertEqual(ledger.reserved("measured"), 2)

    def ledger(self):
        ledger = admission_reservations.Ledger({
            "version": 1, "reservations": {}, "breaches": {}})
        ledger.reserve("turn", "owner", "provider", {
            pool: {"points": 2, "window_end": RESET.isoformat()}
            for pool in ("measured", "unknown")}, NOW)
        return ledger

    def evidence(self, **extra):
        return {"version": 1, "coverage": {"measured": dict({
            "lag_seconds": 60, "source": "synthetic lag fixture",
            "observed_at": NOW.isoformat(), "read_at": NOW.isoformat()},
            **extra)}}

    def reading(self, ledger, seconds, reset=RESET):
        ledger.observe("measured", {"used_pct": 92,
            "when": (NOW + datetime.timedelta(seconds=seconds)).isoformat(),
            "resets": reset.isoformat()})

    def test_release_needs_completion_lag_and_a_covering_meter(self):
        ledger = self.ledger()
        self.reading(ledger, 120)
        ledger.reconcile(NOW + datetime.timedelta(seconds=120), self.evidence())
        self.assertEqual(ledger.reserved("measured"), 2)
        ledger.complete("turn", NOW + datetime.timedelta(seconds=10))
        self.reading(ledger, 69)
        ledger.reconcile(NOW + datetime.timedelta(seconds=120), self.evidence())
        self.assertEqual(ledger.reserved("measured"), 2)
        self.reading(ledger, 70)
        ledger.reconcile(NOW + datetime.timedelta(seconds=120), self.evidence())
        self.assertEqual(ledger.reserved("measured"), 0)
        self.assertEqual(ledger.reserved("unknown"), 2)
        event, = [item for item in ledger.report(NOW)["breaches"]
                  if item["kind"] == "meter covered"]
        self.assertEqual((event["reservation"], event["pool"], event["source"]),
                         ("turn", "measured", "synthetic lag fixture"))

    def test_absent_invalid_or_future_coverage_evidence_keeps_the_charge(self):
        # Kept only until the assumed hour (UNMEASURED_LAG_SECONDS) passes:
        # this reconciles 120 s after completion. After the hour these
        # inputs release:
        # test_no_valid_coverage_entry_releases_at_the_assumed_hour.
        for evidence in (None, {}, self.evidence(source=""),
                         self.evidence(lag_seconds=-1),
                         self.evidence(lag_seconds=True),
                         self.evidence(read_at=RESET.isoformat())):
            ledger = self.ledger()
            ledger.complete("turn", NOW)
            self.reading(ledger, 120)
            ledger.reconcile(NOW + datetime.timedelta(seconds=120), evidence)
            self.assertEqual(ledger.reserved("measured"), 2)

    def test_no_valid_coverage_entry_releases_at_the_assumed_hour(self):
        # F983 (Main 491): a completed charge never holds its pool to the
        # window's end. The dashboard drops an invalid calibration
        # (admission._coverage), and a file with none has no coverage key
        # (Hamming's seat f983b), so every pool without a valid entry gets
        # the assumed hour; holding them to the reset was the outage.
        later = NOW + datetime.timedelta(days=1)
        hours = 2 * admission_reservations.UNMEASURED_LAG_SECONDS
        cases = (("no file", None),
                 ("no coverage key", {"version": 1, "samples": []}),
                 ("empty source", self.evidence(source="")),
                 ("negative lag", self.evidence(lag_seconds=-1)),
                 ("boolean lag", self.evidence(lag_seconds=True)),
                 ("future read", self.evidence(read_at=later.isoformat())),
                 ("version 2", dict(self.evidence(), version=2)))
        for name, evidence in cases:
            with self.subTest(name):
                ledger = admission_reservations.Ledger({
                    "version": 1, "reservations": {}, "breaches": {}})
                ledger.reserve("turn", "owner", "provider", {"measured": {
                    "points": 2, "window_end": later.isoformat()}}, NOW)
                ledger.complete("turn", NOW)
                self.reading(ledger, hours, later)
                ledger.reconcile(NOW + datetime.timedelta(seconds=hours),
                                 evidence)
                self.assertEqual(ledger.reserved("measured"), 0)

    def test_the_tracked_claude_week_lag_releases_and_not_before(self):
        # F1103: the tracked calibration names the Claude week's measured
        # lag (docs/plan/notes/f983-release-completed-charges.md, "F1103:
        # the Claude week's release lag"), so a completed charge releases at
        # a reading that lag after its end, not at the assumed hour.
        with open(admission.DEFAULT_COVERAGE, encoding="utf-8") as stream:
            body = json.load(stream)
        pool = "Claude week"
        entry = body["coverage"].get(pool)
        self.assertIsNotNone(entry, "no tracked coverage entry for " + pool)
        ended = admission_reservations.instant(entry["read_at"]) + (
            datetime.timedelta(days=1))
        window_end = ended + datetime.timedelta(days=5)
        evidence = admission_reservations.measured_coverage(body, pool, ended)
        self.assertIsNotNone(evidence)
        lag = evidence["lag_seconds"]
        self.assertLess(lag, admission_reservations.UNMEASURED_LAG_SECONDS)
        for after, held in ((lag - 1, 2), (lag, 0)):
            with self.subTest(after=after):
                ledger = admission_reservations.Ledger({
                    "version": 1, "reservations": {}, "breaches": {}})
                ledger.reserve("turn", "owner", "provider", {pool: {
                    "points": 2, "window_end": window_end.isoformat()}},
                    ended - datetime.timedelta(minutes=5))
                ledger.complete("turn", ended)
                at = ended + datetime.timedelta(seconds=after)
                ledger.observe(pool, {"used_pct": 50, "when": at.isoformat(),
                                      "resets": window_end.isoformat()})
                ledger.reconcile(at, body)
                self.assertEqual(ledger.reserved(pool), held)

    def test_wrong_window_and_future_meters_cannot_cover_a_charge(self):
        for seconds, reset in ((120, RESET + datetime.timedelta(days=1)),
                               (121, RESET)):
            ledger = self.ledger()
            ledger.complete("turn", NOW)
            self.reading(ledger, seconds, reset)
            ledger.reconcile(NOW + datetime.timedelta(seconds=120),
                             self.evidence())
            self.assertEqual(ledger.reserved("measured"), 2)

    def test_a_repeated_completion_cannot_move_the_recorded_end_earlier(self):
        ledger = self.ledger()
        ended = NOW + datetime.timedelta(seconds=60)
        ledger.complete("turn", ended)
        ledger.complete("turn", NOW)
        self.reading(ledger, 119)
        ledger.reconcile(NOW + datetime.timedelta(seconds=120), self.evidence())
        self.assertEqual(ledger.reserved("measured"), 2)

    def test_a_later_repeated_completion_moves_the_recorded_end_later(self):
        # Why foreman_session.drain_held completes a turn once (Main 666): a
        # second completion at a live CLI's exit would hold the charge
        # its lag past that exit, not past the turn's result.
        ledger = self.ledger()
        ledger.complete("turn", NOW)
        ledger.complete("turn", NOW + datetime.timedelta(seconds=60))
        self.reading(ledger, 119)
        ledger.reconcile(NOW + datetime.timedelta(seconds=120), self.evidence())
        self.assertEqual(ledger.reserved("measured"), 2)


class MeasurementTest(unittest.TestCase):
    """The producer of cost measurements: a pool's points per cached read,
    fitted from its meter and the logged turns that drew on it (F949)."""

    def reading(self, minutes, used, reset=RESET):
        return {"pool": "one", "when": at(minutes).isoformat(),
                "used_pct": used, "resets": reset.isoformat()}

    def steps(self, *spec):
        """(start minute, end minute, cached reads) per step."""
        events = []
        for start, end, reads in spec:
            events.append((at(start).timestamp(), "start", 0))
            events.append((at(end).timestamp(), "finish", reads))
        return events

    def measure(self, history, logs, now=None):
        return admission_reservations.measure(
            history, {"one": logs}, now or at(60))

    def test_a_sole_consumers_reads_fit_the_meters_rise(self):
        history = [self.reading(0, 0), self.reading(10, 10),
                   self.reading(20, 30)]
        logs = {"session-a": self.steps((1, 2, 1_000_000),
                                        (12, 15, 2_000_000))}

        body = self.measure(history, logs)

        self.assertEqual(body["version"], 1)
        self.assertAlmostEqual(body["rates"]["one"]["points_per_read"], 1e-5)
        self.assertEqual(body["rates"]["one"]["intervals"], 2)
        points = sorted(sample["points"] for sample in body["samples"])
        self.assertEqual([round(value, 6) for value in points], [10.0, 20.0])
        sample = admission_reservations.measured_maximum(
            body, "one", "turn/cold", at(60))
        self.assertAlmostEqual(sample["points"], 20.0)
        self.assertEqual(sample["service_seconds"], 180)
        self.assertIn("session-a", sample["source"])

    def test_steps_apart_by_more_than_the_gap_are_separate_turns(self):
        history = [self.reading(0, 0), self.reading(30, 30)]
        logs = {"session-a": self.steps((1, 2, 1_000_000), (3, 4, 1_000_000),
                                        (20, 21, 1_000_000))}

        body = self.measure(history, logs)

        self.assertEqual(
            sorted(round(sample["points"], 6) for sample in body["samples"]),
            [10.0, 20.0])

    def test_turn_stamps_split_turns_however_long_a_step_waits(self):
        # foreman_session stamps each turn's start; a step that starts long
        # after the one before it (a long build) is still the same turn.
        history = [self.reading(0, 0), self.reading(30, 30)]
        events = ([(at(1).timestamp(), "turn", 0)]
                  + self.steps((1, 2, 1_000_000), (12, 13, 1_000_000))
                  + [(at(20).timestamp(), "turn", 0)]
                  + self.steps((20, 21, 1_000_000)))

        body = self.measure(history, {"session-a": events})

        self.assertEqual(
            sorted(round(sample["points"], 6) for sample in body["samples"]),
            [10.0, 20.0])

    def test_a_rise_with_no_logged_read_is_reported_not_fitted(self):
        history = [self.reading(0, 0), self.reading(10, 10),
                   self.reading(20, 25)]
        logs = {"session-a": self.steps((1, 2, 1_000_000))}

        body = self.measure(history, logs)

        self.assertAlmostEqual(body["rates"]["one"]["points_per_read"], 1e-5)
        self.assertEqual(body["rates"]["one"]["unlogged_rise"], 15)

    def test_future_meter_growth_does_not_calibrate_a_funding_rate(self):
        history = [self.reading(0, 0), self.reading(10, 10),
                   self.reading(20, 90)]
        logs = {"session-a": self.steps((1, 2, 1_000_000),
                                         (12, 13, 1_000_000))}
        body = self.measure(history, logs, now=at(15))
        self.assertAlmostEqual(body["rates"]["one"]["points_per_read"], 1e-5)
        self.assertEqual(body["rates"]["one"]["intervals"], 1)

    def test_a_reset_is_not_a_rise_and_starts_a_new_window(self):
        later = RESET + datetime.timedelta(hours=5)
        history = [self.reading(0, 80), self.reading(10, 90),
                   self.reading(20, 5, reset=later),
                   self.reading(30, 15, reset=later)]
        logs = {"session-a": self.steps((1, 2, 1_000_000),
                                        (21, 22, 1_000_000))}

        body = self.measure(history, logs)

        self.assertAlmostEqual(body["rates"]["one"]["points_per_read"], 1e-5)
        self.assertEqual(body["rates"]["one"]["intervals"], 2)

    def test_the_measure_command_reads_opencode_turn_logs_into_samples(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        pools = os.path.join(root.name, "pools.toml")
        with open(pools, "w", encoding="utf-8") as stream:
            stream.write('[[pool]]\nname = "one"\nkind = "weekly"\n'
                         'providers = ["test"]\ntarget = 95\n')
        history = os.path.join(root.name, "history.json")
        with open(history, "w", encoding="utf-8") as stream:
            json.dump([self.reading(0, 0), self.reading(10, 10)], stream)
        sessions = os.path.join(root.name, "sessions")
        os.makedirs(sessions)
        state = os.path.join(sessions, "foreman-20.session.json")
        with open(state, "w", encoding="utf-8") as stream:
            json.dump({"model": "test/model", "backend": "opencode"}, stream)
        with open(state + ".turns.jsonl", "w", encoding="utf-8") as stream:
            for kind, minute, reads in (("step_start", 1, None),
                                        ("step_finish", 2, 1_000_000)):
                part = {"tokens": {"cache": {"read": reads}}} if reads else {}
                stream.write(json.dumps({
                    "type": kind, "timestamp": int(at(minute).timestamp()
                                                   * 1000),
                    "part": part}) + "\n")
            stream.write("not json\n")
        out_path = os.path.join(root.name, "cost_measurements.json")
        coverage = {"one": {"lag_seconds": 60,
                     "source": "synthetic calibration",
                     "observed_at": at(0).isoformat(),
                     "read_at": at(0).isoformat()}}
        with open(out_path, "w", encoding="utf-8") as stream:
            json.dump({"version": 1, "coverage": coverage}, stream)

        out, err = io.StringIO(), io.StringIO()
        status = admission.main([
            "measure", "--sessions", sessions, "--pools", pools,
            "--runs", os.path.join(root.name, "runs"),
            "--history", history, "--out", out_path,
            "--now", at(60).isoformat()], out, err)

        self.assertEqual((status, err.getvalue()), (0, ""))
        with open(out_path, encoding="utf-8") as stream:
            body = json.load(stream)
        sample = admission_reservations.measured_maximum(
            body, "one", "turn/cold", at(60))
        self.assertAlmostEqual(sample["points"], 10.0)
        self.assertEqual(sample["service_seconds"], 60)
        self.assertIn("foreman-20", sample["source"])
        self.assertEqual(body["coverage"], coverage)

    def test_a_pool_with_no_logged_reads_has_no_rate_and_no_sample(self):
        history = [self.reading(0, 0), self.reading(10, 10)]

        body = self.measure(history, {})

        self.assertNotIn("one", body["rates"])
        self.assertEqual(body["samples"], [])
        self.assertIsNone(admission_reservations.measured_maximum(
            body, "one", "turn/cold", at(60)))

    def claude_logs(self, events):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        state = os.path.join(root.name, "foreman-20.session.json")
        with open(state, "w", encoding="utf-8") as stream:
            json.dump({"model": "max/opus", "backend": "claude"}, stream)
        with open(state + ".turns.jsonl", "w", encoding="utf-8") as stream:
            for event in events:
                stream.write(json.dumps(event) + "\n")
        return admission.turn_logs(root.name, [
            {"name": "one", "providers": ["claude"]}], at(60))

    def stamp(self, kind, minute):
        return {"type": "dcfs_turn", "event": kind,
                "timestamp": int(at(minute).timestamp() * 1000)}

    def result(self, reads):
        return {"type": "result", "usage": {"cache_read_input_tokens": reads,
                "input_tokens": 999, "output_tokens": 999,
                "cache_creation_input_tokens": 999}}

    def test_claude_result_reads_are_charged_at_the_stamped_turn_end(self):
        events = [self.stamp("start", 1),
                  {"type": "assistant", "message": {"usage": {
                      "cache_read_input_tokens": 1_000_000}}},
                  self.result(1_000_000),
                  self.stamp("end", 3), self.stamp("start", 4),
                  self.result(2_000_000), self.stamp("end", 7)]
        logs = self.claude_logs(events)
        body = admission_reservations.measure(
            [self.reading(0, 0), self.reading(10, 30)], logs, at(60))
        self.assertEqual([sample["points"] for sample in body["samples"]],
                         [10, 20])
        self.assertEqual([sample["service_seconds"] for sample in
                          body["samples"]], [120, 180])
        self.assertEqual(body["samples"][0]["observed_at"], at(3).isoformat())

    def test_unstamped_incomplete_or_invalid_claude_usage_is_no_evidence(self):
        for events in ([self.result(1_000_000)],
                       [self.stamp("start", 1), self.result(1_000_000)],
                       [self.result(1_000_000), self.stamp("end", 3)],
                       [self.stamp("start", 1), self.result(-1),
                        self.stamp("end", 3)],
                       [self.stamp("start", 1), self.result(True),
                        self.stamp("end", 3)],
                       [self.stamp("start", 3), self.result(1_000_000),
                        self.stamp("end", 1)]):
            with self.subTest(events=events):
                logs = self.claude_logs(events)
                body = admission_reservations.measure(
                    [self.reading(0, 0), self.reading(10, 30)], logs, at(60))
                self.assertEqual(body["samples"], [])


if __name__ == "__main__":
    unittest.main()
