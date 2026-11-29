# SPDX-License-Identifier: MIT
"""Admission CLI transactions with isolated pools, meters and ledger."""

import datetime
import io
import json
import os
import tempfile
import unittest
from unittest import mock

import admission
import admission_reservations
import deferred_launch

NOW = datetime.datetime(2026, 11, 14, 12, tzinfo=datetime.timezone.utc)
RESET = NOW + datetime.timedelta(hours=1)


class ReservationTest(unittest.TestCase):

    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.root = root.name
        self.pools = os.path.join(self.root, "pools.toml")
        self.history = os.path.join(self.root, "history.json")
        self.ledger = os.path.join(self.root, "reservations.json")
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
        """TypeOK/Fail identify every hold."""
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
        (Fail never applies to it); a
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
        """Init, existing ledger schema."""
        ledger = admission_reservations.Ledger({
            "version": 1, "reservations": {}, "breaches": {}})
        self.assertEqual(ledger.waiting(), {})
        self.assertEqual(ledger.body.get("arrivals", 0), 0)

    def test_join_keeps_arrival_and_reserve_removes_waiting_atomically(self):
        """Request/WalkStep/Message."""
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
        """TypeOK."""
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

    def report(self, now=NOW):
        out, err = io.StringIO(), io.StringIO()
        status = admission.main([
            "reservation-report", "--reservations", self.ledger,
            "--now", now.isoformat()], out, err)
        self.assertEqual((status, err.getvalue()), (0, ""))
        return json.loads(out.getvalue())

    def test_a_report_without_a_ledger_creates_none(self):
        # The listing, not only the ledger: a report must not create the
        # lock file (reservations.json.lock) either.
        before = sorted(os.listdir(self.root))
        self.assertEqual(self.report()["reservations"], {})
        self.assertFalse(os.path.exists(self.ledger))
        self.assertEqual(sorted(os.listdir(self.root)), before)

    def test_unused_capacity_admits_lower_work_despite_burn_and_class(self):
        with open(self.history, "w", encoding="utf-8") as stream:
            json.dump([{"pool": "one", "when": (NOW - datetime.timedelta(
                hours=1)).isoformat(), "resets": RESET.isoformat(),
                "used_pct": 0}, {"pool": "one", "when": NOW.isoformat(),
                "resets": RESET.isoformat(), "used_pct": 92}], stream)
        status, _, why = self.check("fit-lower", "1", deciding=False,
                                    extra=("--coordinator", "Lamport"))
        self.assertEqual((status, why), (0, ""))

    def complete(self, key, when):
        self.assertEqual(admission.main([
            "reservation-complete", "--reservation-id", key,
            "--reservations", self.ledger, "--now", when.isoformat()],
            io.StringIO(), io.StringIO()), 0)

    def test_a_zero_length_window_keeps_no_reservation(self):
        with open(self.pools, "a", encoding="utf-8") as stream:
            stream.write("window_seconds = 0\n")
        self.assertEqual(self.check("instant")[0], 0)
        self.assertEqual(self.report()["reservations"], {})
        self.assertEqual(self.report()["breaches"], [])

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

    def test_boolean_window_lengths_do_not_mean_zero_length(self):
        with open(self.pools, "a", encoding="utf-8") as stream:
            stream.write("window_seconds = false\n")
        status, _, why = self.check("bad-window")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertIn("cannot read the pools file", why)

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


class TwoModelJobTest(unittest.TestCase):
    """A job of two models is one entry priced per pool
    (docs/plan/notes/f1100-waiting-set.md, "A job of two models").

    Nothing is priced now (F1276); the pools keep their old bounds, which
    admission does not read."""

    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.root = root.name
        self.pools = os.path.join(self.root, "pools.toml")
        self.history = os.path.join(self.root, "history.json")
        self.ledger = os.path.join(self.root, "reservations.json")
        self.marks = os.path.join(self.root, "marks.json")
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

    def reservation(self):
        return admission_reservations.read(self.ledger).body[
            "reservations"]["job"]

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
        # Request joins only an absent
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


class CompletionTest(unittest.TestCase):
    def ledger(self):
        ledger = admission_reservations.Ledger({
            "version": 1, "reservations": {}, "breaches": {}})
        ledger.reserve("turn", "owner", "provider", {}, NOW, hold_slots=True,
                       holder={"pid": 1, "start_time": "1"})
        return ledger

    def ended(self, ledger):
        return ledger.body["reservations"]["turn"]["completed_at"]

    def test_completion_cli_records_an_end(self):
        with tempfile.TemporaryDirectory() as root:
            path = os.path.join(root, "reservations.json")
            admission_reservations.write(path, self.ledger().body)
            error = io.StringIO()
            status = admission.main(["reservation-complete", "--reservation-id",
                "turn", "--reservations", path, "--now", NOW.isoformat()],
                io.StringIO(), error)
            self.assertEqual((status, error.getvalue()), (0, ""))
            with admission_reservations.transaction(path) as ledger:
                self.assertEqual(self.ended(ledger), NOW.isoformat())

    def test_a_repeated_completion_cannot_move_the_recorded_end_earlier(self):
        ledger = self.ledger()
        ended = NOW + datetime.timedelta(seconds=60)
        ledger.complete("turn", ended)
        ledger.complete("turn", NOW)
        self.assertEqual(self.ended(ledger), ended.isoformat())

    def test_a_later_repeated_completion_moves_the_recorded_end_later(self):
        ledger = self.ledger()
        ended = NOW + datetime.timedelta(seconds=60)
        ledger.complete("turn", NOW)
        ledger.complete("turn", ended)
        self.assertEqual(self.ended(ledger), ended.isoformat())

    def test_reconcile_drops_a_completed_reservation(self):
        ledger = self.ledger()
        ledger.reconcile(NOW)
        self.assertIn("turn", ledger.body["reservations"])
        ledger.complete("turn", NOW)
        ledger.reconcile(NOW)
        self.assertEqual(ledger.body["reservations"], {})
