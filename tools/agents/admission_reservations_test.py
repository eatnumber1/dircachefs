# SPDX-License-Identifier: MIT
"""Admission CLI transactions with isolated pools, meters and ledger."""

import concurrent.futures
import datetime
import io
import json
import os
import tempfile
import threading
import unittest
from unittest import mock

import admission
import admission_reservations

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

    def meter(self, used, reset=RESET, when=NOW):
        with open(self.history, "w", encoding="utf-8") as stream:
            json.dump([{"pool": "one", "when": when.isoformat(),
                        "resets": reset.isoformat(), "used_pct": used}], stream)

    def check(self, key, bound="2", now=NOW, extra=(), deciding=True):
        out, err = io.StringIO(), io.StringIO()
        argv = ["check", "--model", "test/model", "--priority", "1",
                "--cost-rate", "0", "--pools", self.pools,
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

    def test_exempt_and_ordinary_checks_read_the_same_shared_charge(self):
        self.assertEqual(self.check("exempt")[0], 0)
        status, _, why = self.check("second", deciding=False)
        self.assertEqual(status, 1)
        self.assertIn("ceiling", why)
        self.assertEqual(set(self.report()["reservations"]), {"exempt"})
        self.assertEqual(self.report()["accounted_points"], {"one": 94})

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

    def test_a_zero_length_window_keeps_no_reservation(self):
        with open(self.pools, "a", encoding="utf-8") as stream:
            stream.write("window_seconds = 0\n")
        self.assertEqual(self.check("instant")[0], 0)
        self.assertEqual(self.report()["reservations"], {})
        self.assertEqual(self.report()["breaches"], [])

    def test_a_missing_cost_envelope_is_not_replaced_by_a_rate_estimate(self):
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

    def test_missing_cost_is_reported_even_in_a_zero_length_window(self):
        with open(self.pools, "a", encoding="utf-8") as stream:
            stream.write("window_seconds = 0\n")
        self.assertEqual(self.check("instant-unknown", None)[0], 0)
        report = self.report()
        self.assertEqual(report["reservations"], {})
        event, = report["breaches"]
        self.assertEqual(event["kind"], "cost unbounded")

    def test_a_pool_specific_envelope_can_be_configured(self):
        with open(self.pools, "a", encoding="utf-8") as stream:
            stream.write("job_cost_bound_points = 2\n")
        self.assertEqual(self.check("configured", None)[0], 0)
        self.assertEqual(len(self.report()["reservations"]), 1)

    def test_an_expired_meter_cannot_create_an_unreserved_dispatch(self):
        self.meter(0, reset=NOW)
        status, _, why = self.check("expired")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertIn("expired quota window", why)

    def test_boolean_window_lengths_do_not_mean_zero_length(self):
        with open(self.pools, "a", encoding="utf-8") as stream:
            stream.write("window_seconds = false\n")
        status, _, why = self.check("bad-window")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertIn("invalid window length", why)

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

    def test_a_write_failure_never_reports_a_successful_dispatch(self):
        with mock.patch.object(admission_reservations.os, "replace",
                               side_effect=OSError("disk")):
            status, out, why = self.check("disk")
        self.assertEqual(status, admission.NOT_CAPACITY)
        self.assertNotIn("admitted:", out)
        self.assertIn("no answer", why)


if __name__ == "__main__":
    unittest.main()
