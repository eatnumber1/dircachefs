# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for api_credit.py: the spend of the monthly API credit, from the
cost each of our own API runs reported (plan step F611)."""

import datetime
import getpass
import io
import json
import os
import pathlib
import tempfile
import time
import unittest
from unittest import mock

import api_credit
import hermetic_home

UTC = datetime.timezone.utc
# A part of a second: the ledger's times are whole seconds.
FRACTION = datetime.timedelta(milliseconds=300)

setUpModule = hermetic_home.set_up_module
tearDownModule = hermetic_home.tear_down_module


def at(text):
    return datetime.datetime.strptime(
        text, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)


class HermeticTest(unittest.TestCase):

    def test_the_default_ledger_is_not_the_real_one(self):
        # "~user" is the account's own home, whatever $HOME says.
        real = os.path.expanduser(
            api_credit.LEDGER.replace("~", "~" + getpass.getuser(), 1))
        self.assertNotEqual(
            os.path.expanduser(api_credit.LEDGER), real,
            "a test that omits --ledger would write the real ledger")


class PeriodTest(unittest.TestCase):
    """The credit's window is the promotional tranche's own grant and
    expiry, recorded from a Console reading; none is assumed."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")

    def test_the_period_is_the_recorded_window(self):
        api_credit.write_window(self.ledger, at("2026-11-07T01:46:14Z"),
                                at("2026-12-10T00:00:00Z"))

        start, end = api_credit.period(self.ledger, at("2026-11-20T00:00:00Z"))

        self.assertEqual(start, at("2026-11-07T01:46:14Z"))
        self.assertEqual(end, at("2026-12-10T00:00:00Z"))

    def test_no_recorded_window_is_unknown_not_assumed(self):
        with self.assertRaisesRegex(api_credit.CreditError, "unknown"):
            api_credit.period(self.ledger, at("2026-11-20T00:00:00Z"))

    def test_a_time_outside_the_window_is_no_answer(self):
        api_credit.write_window(self.ledger, at("2026-11-07T01:46:14Z"),
                                at("2026-12-10T00:00:00Z"))

        for when in ("2026-11-07T01:46:13Z", "2026-12-10T00:00:00Z"):
            with self.assertRaisesRegex(api_credit.CreditError, "window"):
                api_credit.period(self.ledger, at(when))

    def test_a_torn_or_odd_window_file_is_no_answer(self):
        path = self.ledger + api_credit.WINDOW_SUFFIX
        for text in ("", "{", "[]", '{"start": "x", "end": "y"}',
                     '{"start": "2026-12-10T00:00:00Z", '
                     '"end": "2026-11-07T00:00:00Z"}'):
            with open(path, "w", encoding="utf-8") as f:
                f.write(text)

            with self.assertRaises(api_credit.CreditError, msg=text):
                api_credit.window(self.ledger)

    def test_a_window_that_ends_before_it_starts_is_not_recorded(self):
        for start, end in (("2026-12-10T00:00:00Z", "2026-11-07T00:00:00Z"),
                           ("2026-11-07T00:00:00Z", "2026-11-07T00:00:00Z")):
            with self.assertRaises(api_credit.CreditError):
                api_credit.write_window(self.ledger, at(start), at(end))

            self.assertFalse(os.path.exists(
                self.ledger + api_credit.WINDOW_SUFFIX))

    def test_a_new_reading_replaces_the_window(self):
        api_credit.write_window(self.ledger, at("2026-11-07T01:46:14Z"),
                                at("2026-12-10T00:00:00Z"))
        api_credit.write_window(self.ledger, at("2026-12-10T00:00:00Z"),
                                at("2027-01-10T00:00:00Z"))

        self.assertEqual(api_credit.window(self.ledger),
                         (at("2026-12-10T00:00:00Z"),
                          at("2027-01-10T00:00:00Z")))

    def test_no_renewal_day_is_assumed_anywhere(self):
        self.assertNotIn("ASSUMPTION", api_credit.__doc__)
        self.assertFalse(hasattr(api_credit, "RENEWAL_DAY"))


class RecordReadingTest(unittest.TestCase):
    """The reading and the window of one Console reading land together or
    not at all, under one flock."""

    W1 = (at("2026-10-01T00:00:00Z"), at("2026-11-30T00:00:00Z"))
    W2 = (at("2026-11-07T01:46:14Z"), at("2026-12-10T00:00:00Z"))
    READ_AT = at("2026-11-09T00:00:00Z")

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")

    def test_the_reading_and_the_window_are_both_recorded(self):
        api_credit.write_window(self.ledger, *self.W1)

        result = api_credit.record_reading(
            self.ledger, *self.W2, 150_000_000, self.READ_AT, 200_000_000)

        self.assertTrue(result)
        self.assertEqual(api_credit.window(self.ledger), self.W2)
        self.assertEqual(
            api_credit.reading(self.ledger),
            (150_000_000, self.READ_AT, 200_000_000, self.W2[0]))

    def test_a_failed_reading_write_leaves_the_previous_window(self):
        api_credit.write_window(self.ledger, *self.W1)

        with mock.patch.object(api_credit.tempfile, "mkstemp",
                               side_effect=OSError("no space")):
            with self.assertRaises(OSError):
                api_credit.record_reading(
                    self.ledger, *self.W2, 150_000_000, self.READ_AT)

        self.assertEqual(api_credit.window(self.ledger), self.W1)
        with self.assertRaisesRegex(api_credit.CreditError, "no Console"):
            api_credit.reading(self.ledger)

    def test_a_reading_older_than_the_held_one_keeps_both(self):
        api_credit.record_reading(
            self.ledger, *self.W1, 150_000_000, self.READ_AT)

        result = api_credit.record_reading(
            self.ledger, *self.W2, 100_000_000,
            self.READ_AT - datetime.timedelta(hours=1))

        self.assertIsNone(result)
        self.assertEqual(api_credit.window(self.ledger), self.W1)
        self.assertEqual(api_credit.reading(self.ledger)[0], 150_000_000)

    def test_a_window_that_ends_before_it_starts_changes_nothing(self):
        with self.assertRaises(api_credit.CreditError):
            api_credit.record_reading(
                self.ledger, self.W2[1], self.W2[0], 1, self.READ_AT)

        self.assertFalse(os.path.exists(
            self.ledger + api_credit.READING_SUFFIX))

    def test_a_reading_with_no_offset_is_refused(self):
        with self.assertRaises(TypeError):
            api_credit.record_reading(
                self.ledger, *self.W2, 1, datetime.datetime(2026, 11, 9))


# A reading taken long enough after the last cost, 12:30, to be quiet.
QUIET = at("2026-11-08T13:05:00Z")


class LagMeasurementTest(unittest.TestCase):
    """The settle time rests on the live measurement of 2026-11-09 (a charge
    of $0.0404 at 06:04:48Z, the Console showing it at 06:04:57Z): at least
    twice the worst lag seen (docs/plan/notes/console-lag-2026-11-09.md)."""

    def test_the_settle_time_is_at_least_twice_the_worst_lag_seen(self):
        self.assertEqual(api_credit.LAG_SEEN_SECONDS, 9)
        self.assertGreater(api_credit.LAG_SEEN_SECONDS, 0)
        self.assertGreaterEqual(
            api_credit.LAG_SETTLE_SECONDS, 2 * api_credit.LAG_SEEN_SECONDS)
        self.assertEqual(api_credit.LAG_SETTLE_SECONDS, 120)


class LiveBoundaryTest(unittest.TestCase):
    """A reading confirms exactly LAG_SETTLE_SECONDS after the last cost, at
    the live value (followups row F794)."""

    WINDOW = (at("2026-11-07T01:46:14Z"), at("2026-12-10T00:00:00Z"))
    COST = at("2026-11-08T12:30:00Z")

    def confirmed_after(self, seconds):
        with tempfile.TemporaryDirectory() as directory:
            ledger = os.path.join(directory, "ledger.jsonl")
            api_credit.record_reading(
                ledger, *self.WINDOW, 200_000_000, at("2026-11-08T12:00:00Z"))
            api_credit.record(ledger, self.COST, "m", 5.0, "r")
            when = self.COST + datetime.timedelta(seconds=seconds)
            api_credit.record_reading(
                ledger, *self.WINDOW, 195_000_000, when)
            return api_credit.confirmed_at(ledger) == when

    def test_a_reading_one_second_short_of_the_settle_time_is_unconfirmed(
            self):
        self.assertFalse(self.confirmed_after(
            api_credit.LAG_SETTLE_SECONDS - 1))

    def test_a_reading_at_the_settle_time_confirms(self):
        self.assertTrue(self.confirmed_after(api_credit.LAG_SETTLE_SECONDS))


class LagDateTest(unittest.TestCase):
    """The measurement date opens admission, and without it the gate
    closes."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")

    def test_the_lag_is_measured_from_the_note_of_2026_11_09(self):
        # The date of docs/plan/notes/console-lag-2026-11-09.md (UTC): one
        # sample, accepted for this land (Main, 2026-11-08); more samples
        # and the lag recording follow in F804.
        self.assertEqual(api_credit.LAG_SETTLE_MEASURED, "2026-11-09")
        self.assertIsNone(
            api_credit.admissible(self.ledger, 100_000_000, 0, 1_000_000))

    def test_an_unmeasured_lag_closes_admission(self):
        with mock.patch.object(api_credit, "LAG_SETTLE_MEASURED", None):
            self.assertEqual(
                api_credit.admissible(self.ledger, 100_000_000, 0, 1_000_000),
                "unmeasured")


class MeasuredTest(unittest.TestCase):
    """Admission is closed until LAG_SETTLE_SECONDS is measured (Lamport,
    2026-11-08: the margin rests on it, so a forgotten follow-up must fail
    closed), save for a measurement run, marked by a file."""

    def setUp(self):
        # The gate is closed here whatever the live date is.
        unmeasured = mock.patch.object(api_credit, "LAG_SETTLE_MEASURED",
                                       None)
        unmeasured.start()
        self.addCleanup(unmeasured.stop)
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")

    def test_a_marker_that_is_a_hard_link_does_not_open_admission(self):
        # A link to the ledger takes its mtime from every append.
        with open(self.ledger, "w", encoding="utf-8"):
            pass
        os.link(self.ledger, self.ledger + api_credit.MEASURING_SUFFIX)

        self.assertEqual(
            api_credit.admissible(self.ledger, 100_000_000, 0, 1_000_000),
            "unmeasured")

    def test_the_measuring_marker_opens_admission(self):
        with open(self.ledger + api_credit.MEASURING_SUFFIX, "w",
                  encoding="utf-8"):
            pass

        self.assertIsNone(
            api_credit.admissible(self.ledger, 100_000_000, 0, 1_000_000))

    def test_a_forgotten_marker_expires(self):
        # Opus r7: a marker left behind must not open api/ for good.
        marker = self.ledger + api_credit.MEASURING_SUFFIX
        with open(marker, "w", encoding="utf-8"):
            pass
        old = time.time() - api_credit.MEASURING_MAX_SECONDS - 60
        os.utime(marker, (old, old))

        self.assertEqual(
            api_credit.admissible(self.ledger, 100_000_000, 0, 1_000_000),
            "unmeasured")
        self.assertIn("expired", api_credit.unmeasured_text(self.ledger))

    def test_a_marker_dated_in_the_future_does_not_open_admission(self):
        marker = self.ledger + api_credit.MEASURING_SUFFIX
        with open(marker, "w", encoding="utf-8"):
            pass
        later = time.time() + 10 * 24 * 3600
        os.utime(marker, (later, later))

        self.assertEqual(
            api_credit.admissible(self.ledger, 100_000_000, 0, 1_000_000),
            "unmeasured")

    def test_a_marker_that_is_a_symlink_does_not_open_admission(self):
        # ln -s ledger.jsonl ledger.jsonl.measuring would stay fresh.
        with open(self.ledger, "w", encoding="utf-8"):
            pass
        marker = self.ledger + api_credit.MEASURING_SUFFIX
        os.symlink(self.ledger, marker)

        self.assertEqual(
            api_credit.admissible(self.ledger, 100_000_000, 0, 1_000_000),
            "unmeasured")
        self.assertIn("regular file", api_credit.unmeasured_text(self.ledger))

    def test_only_a_dated_measurement_opens_admission(self):
        for value in ("", "yesterday", 20261109, True, ["2026-11-09"],
                      "2026-13-45"):
            with mock.patch.object(api_credit, "LAG_SETTLE_MEASURED",
                                   value):
                self.assertEqual(api_credit.admissible(
                    self.ledger, 100_000_000, 0, 1_000_000), "unmeasured",
                    repr(value))

    def test_a_measured_lag_opens_admission(self):
        with mock.patch.object(api_credit, "LAG_SETTLE_MEASURED",
                               "2026-11-09"):
            self.assertIsNone(api_credit.admissible(
                self.ledger, 100_000_000, 0, 1_000_000))

    def test_the_other_limits_still_apply_when_measured(self):
        with mock.patch.object(api_credit, "LAG_SETTLE_MEASURED",
                               "2026-11-09"):
            self.assertIsNone(api_credit.admissible(
                self.ledger, 100_000_000, 29_000_000, 2_000_000))
            self.assertEqual(api_credit.admissible(
                self.ledger, 100_000_000, 53_000_000, 2_000_000), "unread")
            self.assertEqual(api_credit.admissible(
                self.ledger, 1_000_000, 0, 1_000_000), "credit")

    def test_the_refusal_says_how_to_measure_and_how_to_end_it(self):
        text = api_credit.unmeasured_text(self.ledger)

        self.assertIn("LAG_SETTLE_SECONDS", text)
        self.assertIn(self.ledger + api_credit.MEASURING_SUFFIX, text)
        self.assertIn("remove", text)
        self.assertIn("LAG_SETTLE_MEASURED", text)
        # The clock item is accepted (F794); the text no longer gates on it.
        self.assertNotIn("F794", text)

    def test_the_closed_text_points_at_the_measured_lag(self):
        text = api_credit.unmeasured_text(self.ledger)

        self.assertIn("LAG_SEEN_SECONDS", text)
        self.assertNotIn("from the worst lag seen", text)


class RemainingTest(unittest.TestCase):
    """What is left to admit against is the Console's latest reading less
    what the ledger records since it: the Console is the authority for the
    balance, the ledger only attributes spend (russ, 2026-11-08)."""

    READ_AT = at("2026-11-08T12:00:00Z")
    WINDOW = (at("2026-11-07T01:46:14Z"), at("2026-12-10T00:00:00Z"))

    def setUp(self):
        # These scenarios are laid out on a half-hour scale; the live value
        # (LAG_SETTLE_SECONDS) is pinned by LagMeasurementTest.
        patcher = mock.patch.object(api_credit, "LAG_SETTLE_SECONDS", 1800)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")

    def read(self, left_usd, read_at=READ_AT):
        return api_credit.record_reading(
            self.ledger, *self.WINDOW, round(left_usd * 1e6), read_at)

    def remaining(self, now=at("2026-11-08T14:00:00Z")):
        return api_credit.remaining_micro(self.ledger, now)

    def test_no_reading_is_no_answer(self):
        api_credit.write_window(self.ledger, *self.WINDOW)

        with self.assertRaisesRegex(api_credit.CreditError, "no Console"):
            self.remaining()

    def test_the_reading_alone_is_what_is_left(self):
        self.read(150.0)

        self.assertEqual(self.remaining(), 150_000_000)

    def test_costs_before_the_reading_are_in_it_already(self):
        api_credit.record(self.ledger, at("2026-11-08T11:00:00Z"), "m",
                          10.0, "r")
        self.read(150.0)

        self.assertEqual(self.remaining(), 150_000_000)

    def test_costs_from_the_reading_on_come_off(self):
        self.read(150.0)
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          2.5, "r")

        self.assertEqual(self.remaining(), 147_500_000)

    def test_an_open_reservation_comes_off_whenever_it_was_made(self):
        api_credit.reserve(self.ledger, at("2026-11-08T11:59:59Z"), "m",
                           3.0, "r", "k1")
        self.read(150.0)

        self.assertEqual(self.remaining(), 147_000_000)

    def test_a_newer_reading_replaces_the_older_whole(self):
        self.read(150.0)
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          2.5, "r")
        self.read(140.0, at("2026-11-08T12:45:00Z"))

        self.assertEqual(self.remaining(), 140_000_000)

    def test_an_older_reading_changes_nothing(self):
        self.read(150.0)

        self.assertIsNone(self.read(10.0, at("2026-11-08T11:00:00Z")))
        self.assertEqual(self.remaining(), 150_000_000)

    def test_a_lagged_reading_cannot_raise_what_the_ledger_already_counted(
            self):
        # The Console can lag a run's last costs: a reading that shows the
        # balance before them must not erase them from what is counted.
        self.read(200.0)
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          5.0, "r")
        self.read(200.0, at("2026-11-08T12:45:00Z"))

        self.assertLessEqual(self.remaining(), 195_000_000)

    def test_the_floor_holds_when_the_window_file_is_gone(self):
        # The window is written after the reading: the reading itself says
        # which window it is of.
        self.read(200.0)
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          5.0, "r")
        os.unlink(self.ledger + api_credit.WINDOW_SUFFIX)
        self.read(200.0, at("2026-11-08T12:45:00Z"))

        self.assertLessEqual(self.remaining(), 195_000_000)

    def test_a_reading_with_no_start_is_floored_by_the_windows_start(self):
        # An older reading file has no `start`: the window file says it.
        api_credit.write_window(self.ledger, *self.WINDOW)
        with open(self.ledger + api_credit.READING_SUFFIX, "w",
                  encoding="utf-8") as f:
            f.write('{"left_micro": 200000000, '
                    '"read_at": "2026-11-08T12:00:00Z"}\n')
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          5.0, "r")
        self.read(200.0, at("2026-11-08T12:45:00Z"))

        self.assertLessEqual(self.remaining(), 195_000_000)

    def test_a_lagged_reading_does_not_restart_the_unread_count(self):
        # The floor writes the ledger's own pricing as the reading; the
        # Console has not confirmed those costs, so they stay unread.
        self.read(200.0)
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          5.0, "r")
        self.read(200.0, at("2026-11-08T12:45:00Z"))

        self.assertEqual(self.remaining(), 195_000_000)
        self.assertEqual(api_credit.unread_micro(
            self.ledger, at("2026-11-08T13:00:00Z")), 5_000_000)

    def test_a_bound_row_costing_less_than_its_reserve_does_not_wedge(self):
        # Charged at its reserve, the row may have cost far less. A quiet
        # reading shows the truth, and later intervals must not inherit the
        # gap (Opus r5: the floored base kept a $4 gap for the window).
        self.read(200.0)
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          5.0, "r", bound=True)
        self.read(199.0, QUIET)
        api_credit.record(self.ledger, at("2026-11-08T13:10:00Z"), "m",
                          1.0, "r")
        self.read(198.0, at("2026-11-08T13:45:00Z"))

        self.assertEqual(self.remaining(), 198_000_000)
        self.assertEqual(api_credit.unread_micro(
            self.ledger, at("2026-11-08T14:00:00Z")), 0)

    def test_a_reading_with_no_start_and_no_window_is_floored_too(self):
        with open(self.ledger + api_credit.READING_SUFFIX, "w",
                  encoding="utf-8") as f:
            f.write('{"left_micro": 200000000, '
                    '"read_at": "2026-11-08T12:00:00Z"}\n')
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          5.0, "r")
        self.read(200.0, at("2026-11-08T12:45:00Z"))

        self.assertEqual(self.remaining(), 195_000_000)

    def test_a_reading_inside_the_settle_time_is_floored_and_unconfirmed(self):
        self.read(200.0)
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          5.0, "r")
        self.read(194.0, at("2026-11-08T12:59:00Z"))

        self.assertEqual(api_credit.unread_micro(
            self.ledger, at("2026-11-08T13:30:00Z")), 5_000_000)

    def test_a_reading_after_the_settle_time_confirms_and_restarts(self):
        self.read(200.0)
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          5.0, "r")
        self.read(194.0, QUIET)

        self.assertEqual(self.remaining(), 194_000_000)
        self.assertEqual(api_credit.unread_micro(
            self.ledger, at("2026-11-08T13:30:00Z")), 0)

    def test_a_lagged_reading_then_a_quiet_one_restarts_the_count(self):
        self.read(200.0)
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          5.0, "r")
        self.read(200.0, at("2026-11-08T12:45:00Z"))
        self.read(194.0, QUIET)

        self.assertEqual(api_credit.unread_micro(
            self.ledger, at("2026-11-08T13:30:00Z")), 0)

    def test_the_add_back_counts_from_the_last_confirmed_reading(self):
        # Opus r6 S1, the literal trace: a bound row of $5 that cost $1,
        # then two readings inside the settle time (each floors, neither
        # confirms), then a quiet one. Only the Console's own value counts.
        self.read(200.0)
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          5.0, "r", bound=True)
        self.read(199.0, at("2026-11-08T12:45:00Z"))
        api_credit.record(self.ledger, at("2026-11-08T12:50:00Z"), "m",
                          1.0, "r")
        self.read(198.0, at("2026-11-08T13:15:00Z"))
        self.read(198.0, at("2026-11-08T13:25:00Z"))

        self.assertEqual(self.remaining(at("2026-11-08T13:30:00Z")),
                         198_000_000)
        self.assertEqual(api_credit.unread_micro(
            self.ledger, at("2026-11-08T13:30:00Z")), 0)

    def test_an_add_back_is_capped_by_the_console_reading(self):
        # The Console shows less than the ledger implies: it wins.
        self.read(200.0)
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          5.0, "r", bound=True)
        self.read(190.0, QUIET)

        self.assertEqual(self.remaining(), 190_000_000)

    def test_a_clock_stepped_back_past_the_reading_is_refused(self):
        # Opus high r9: a cost dated before the reading counts nowhere, so
        # with the clock D behind, D of spend would go unseen.
        self.read(200.0, at("2026-11-08T13:00:00Z"))
        api_credit.record(self.ledger, at("2026-11-08T12:40:00Z"), "m",
                          5.0, "r")
        before = at("2026-11-08T12:30:00Z")

        with self.assertRaisesRegex(api_credit.CreditError, "clock"):
            api_credit.remaining_micro(self.ledger, before)
        with self.assertRaisesRegex(api_credit.CreditError, "clock"):
            api_credit.unread_micro(self.ledger, before)

    def test_a_new_window_reading_is_confirmed_only_when_quiet(self):
        # Opus r6 S2: a cost of the new window the Console may not have
        # shown is in neither the floor nor the unread count otherwise.
        old = (at("2026-10-07T00:00:00Z"), self.WINDOW[0])
        api_credit.record_reading(
            self.ledger, *old, 100_000_000, at("2026-11-01T00:00:00Z"))
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          5.0, "r")
        self.read(200.0, at("2026-11-08T12:45:00Z"))

        self.assertEqual(self.remaining(), 195_000_000)
        self.assertEqual(api_credit.unread_micro(
            self.ledger, at("2026-11-08T13:00:00Z")), 5_000_000)

        self.read(194.0, QUIET)

        self.assertEqual(self.remaining(), 194_000_000)
        self.assertEqual(api_credit.unread_micro(
            self.ledger, at("2026-11-08T13:30:00Z")), 0)

    def test_a_first_reading_is_confirmed_only_when_quiet(self):
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          5.0, "r")
        self.read(200.0, at("2026-11-08T12:45:00Z"))

        self.assertEqual(self.remaining(), 195_000_000)
        self.assertEqual(api_credit.unread_micro(
            self.ledger, at("2026-11-08T13:00:00Z")), 5_000_000)

    def test_a_corrupt_reading_is_replaced_without_confirming(self):
        api_credit.write_window(self.ledger, *self.WINDOW)
        with open(self.ledger + api_credit.READING_SUFFIX, "w",
                  encoding="utf-8") as f:
            f.write("not json\n")
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          5.0, "r")
        self.read(200.0, at("2026-11-08T12:45:00Z"))

        self.assertEqual(api_credit.unread_micro(
            self.ledger, at("2026-11-08T13:00:00Z")), 5_000_000)

    def test_a_reading_while_a_request_is_in_flight_never_confirms(self):
        self.read(200.0)
        api_credit.reserve(self.ledger, at("2026-11-08T12:00:30Z"), "m",
                           5.0, "r", "k")
        self.read(200.0, at("2026-11-08T14:00:00Z"))

        self.assertEqual(api_credit.unread_micro(
            self.ledger, at("2026-11-08T14:30:00Z")), 5_000_000)
        self.assertEqual(api_credit.confirmed_at(self.ledger), self.READ_AT)

    def test_readings_taken_while_busy_never_confirm(self):
        # Opus r5 S2: a Console lagging by a growing amount while runs
        # continue is never confirmed, so what is unread stays counted.
        self.read(200.0)
        for number in range(3):
            api_credit.record(self.ledger, at(
                "2026-11-08T12:%02d:00Z" % (10 + 20 * number)), "m",
                10.0, "r")
            self.read(200.0, at("2026-11-08T12:%02d:00Z" % (
                15 + 20 * number)))

        self.assertEqual(api_credit.unread_micro(
            self.ledger, at("2026-11-08T13:20:00Z")), 30_000_000)

    def test_a_ledger_that_cannot_be_read_confirms_nothing(self):
        self.read(200.0)
        with open(self.ledger, "w", encoding="utf-8") as f:
            f.write("not json\n")

        with self.assertRaises(api_credit.CreditError):
            self.read(200.0, QUIET)

    def test_the_unread_spend_is_what_the_ledger_holds_since_the_reading(
            self):
        api_credit.record(self.ledger, at("2026-11-08T11:00:00Z"), "m",
                          10.0, "r")
        self.read(150.0)
        api_credit.record(self.ledger, at("2026-11-08T12:30:00Z"), "m",
                          2.5, "r")
        api_credit.reserve(self.ledger, at("2026-11-08T12:31:00Z"), "m",
                           3.0, "r", "k1")

        self.assertEqual(api_credit.unread_micro(
            self.ledger, at("2026-11-08T13:00:00Z")), 5_500_000)

    def test_a_reading_in_the_same_window_never_rises(self):
        # The promotion only falls within its window.
        self.read(150.0)
        self.read(190.0, at("2026-11-08T12:45:00Z"))

        self.assertEqual(self.remaining(), 150_000_000)

    def test_a_reading_of_a_new_window_is_taken_as_it_is(self):
        self.read(150.0)

        api_credit.record_reading(
            self.ledger, at("2026-12-09T00:00:00Z"), at("2027-01-09T00:00:00Z"),
            190_000_000, at("2026-12-09T01:00:00Z"))

        self.assertEqual(self.remaining(at("2026-12-09T02:00:00Z")),
                         190_000_000)

    def test_a_reading_from_before_the_window_began_is_no_answer(self):
        self.read(150.0, at("2026-11-08T12:00:00Z"))
        api_credit.put_window(
            self.ledger, at("2026-11-09T00:00:00Z"), at("2026-12-10T00:00:00Z"))

        with self.assertRaisesRegex(api_credit.CreditError, "no Console"):
            self.remaining(at("2026-11-09T01:00:00Z"))

    def test_a_torn_reading_file_is_no_answer(self):
        self.read(150.0)
        with open(self.ledger + api_credit.READING_SUFFIX, "w",
                  encoding="utf-8") as f:
            f.write("{")

        with self.assertRaisesRegex(api_credit.CreditError, "not a reading"):
            self.remaining()


class SpentTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")

    def write(self, *rows):
        with open(self.ledger, "w", encoding="utf-8") as out:
            for row in rows:
                out.write(row if isinstance(row, str)
                          else json.dumps(row) + "\n")

    def test_the_spend_is_the_costs_since_the_period_began(self):
        self.write({"when": "2026-11-06T23:00:00Z", "cost_usd": 9.0},
                   {"when": "2026-11-07T01:00:00Z", "cost_usd": 2.5},
                   {"when": "2026-11-08T01:00:00Z", "cost_usd": 1.5})

        self.assertAlmostEqual(
            api_credit.spent(self.ledger, at("2026-11-07T00:00:00Z"),
                             at("2026-12-07T00:00:00Z")), 4.0)

    def test_no_ledger_is_no_spend(self):
        self.assertEqual(api_credit.spent(
            self.ledger, at("2026-11-07T00:00:00Z"),
            at("2026-12-07T00:00:00Z")), 0.0)

    def test_a_row_that_is_not_a_cost_is_no_answer(self):
        for bad in ("not json\n",
                    json.dumps({"when": "2026-11-08T01:00:00Z"}) + "\n",
                    json.dumps({"when": "2026-11-08T01:00:00Z",
                                "cost_usd": "1.0"}) + "\n",
                    json.dumps({"when": "2026-11-08T01:00:00Z",
                                "cost_usd": -1}) + "\n",
                    '{"when": "2026-11-08T01:00:00Z", "cost_usd": NaN}\n',
                    '{"when": "2026-11-08T01:00:00Z", "cost_usd": '
                    'Infinity}\n'):
            self.write(bad)
            with self.assertRaises(api_credit.CreditError):
                api_credit.spent(self.ledger, at("2026-11-07T00:00:00Z"),
                                 at("2026-12-07T00:00:00Z"))

    def test_record_appends_one_row_per_run(self):
        api_credit.record(self.ledger, at("2026-11-08T01:00:00Z"),
                          "claude-opus-5-5", 1.25, "run-a")
        api_credit.record(self.ledger, at("2026-11-08T02:00:00Z"),
                          "claude-opus-5-5", 0.75, "run-b")

        self.assertAlmostEqual(
            api_credit.spent(self.ledger, at("2026-11-07T00:00:00Z"),
                             at("2026-12-07T00:00:00Z")), 2.0)
        with open(self.ledger, encoding="utf-8") as f:
            self.assertEqual(len(f.readlines()), 2)

    def month(self):
        return api_credit.spent(self.ledger, at("2026-11-07T00:00:00Z"),
                                at("2026-12-07T00:00:00Z"))

    def test_a_reservation_counts_until_a_cost_settles_it(self):
        api_credit.reserve(self.ledger, at("2026-11-08T01:00:00Z"), "m",
                           3.0, "run-a", "id-1")
        self.assertAlmostEqual(self.month(), 3.0)

        api_credit.record(self.ledger, at("2026-11-08T01:05:00Z"), "m", 0.25,
                          "run-a", settles="id-1")

        self.assertAlmostEqual(self.month(), 0.25)

    def test_a_reservation_no_cost_settles_stays_counted(self):
        # A proxy that died with a request in flight: its reserve, the most
        # the request could cost, stays spent.
        api_credit.reserve(self.ledger, at("2026-11-08T01:00:00Z"), "m",
                           3.0, "run-a", "id-1")
        api_credit.reserve(self.ledger, at("2026-11-08T01:00:00Z"), "m",
                           2.0, "run-b", "id-2")
        api_credit.record(self.ledger, at("2026-11-08T01:05:00Z"), "m", 0.5,
                          "run-b", settles="id-2")

        self.assertAlmostEqual(self.month(), 3.5)

    def test_a_reservation_that_is_not_a_number_is_no_answer(self):
        for bad in ({"when": "2026-11-08T01:00:00Z", "reserve_usd": "1",
                     "id": "x"},
                    {"when": "2026-11-08T01:00:00Z", "reserve_usd": 1.0},
                    {"when": "2026-11-08T01:00:00Z", "cost_usd": 1.0,
                     "settles": 7}):
            self.write(bad)
            with self.assertRaises(api_credit.CreditError, msg=bad):
                self.month()

    def test_a_short_write_is_an_error(self):
        with mock.patch.object(api_credit.os, "write", return_value=3):
            with self.assertRaises(api_credit.CreditError):
                api_credit.record(self.ledger, at("2026-11-08T01:00:00Z"),
                                  "m", 1.0, "r")


# More syncs than any test's paths hold: a walk that does not end at the
# root fails at this count instead of hanging.
MAX_SYNCS = 1000


def recording_fsync(synced):
    """A stand-in for os.fsync that records the path of each descriptor
    it is given, then syncs it; it fails after MAX_SYNCS calls."""
    fsync = os.fsync

    def record(fd):
        if len(synced) >= MAX_SYNCS:
            raise AssertionError("more than %d syncs" % MAX_SYNCS)
        synced.append(os.readlink("/proc/self/fd/%d" % fd))
        fsync(fd)
    return record


def up_to_root(path):
    """The directories that hold the real path of `path`, its own first, up
    to /: a finite list, PurePosixPath.parents."""
    return [str(parent) for parent in
            pathlib.PurePosixPath(os.path.realpath(path)).parents]


class DurableTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.ledger = os.path.join(os.path.realpath(self.dir.name),
                                   "ledger.jsonl")

    def test_each_row_is_synced_then_every_directory_up_to_the_root(self):
        # Every append, not only the one that creates the ledger: a writer
        # that created it may have died before it synced a directory.
        synced = []
        with mock.patch.object(api_credit.os, "fsync",
                               recording_fsync(synced)):
            api_credit.reserve(self.ledger, at("2026-11-08T01:00:00Z"), "m",
                               1.0, "r", "id-1")
            api_credit.record(self.ledger, at("2026-11-08T01:00:00Z"), "m",
                              1.0, "r", settles="id-1")

        chain = up_to_root(self.ledger)
        self.assertEqual(synced, [self.ledger, *chain, self.ledger, *chain])

    def test_the_marker_is_synced_then_every_directory_up_to_the_root(self):
        synced = []
        with mock.patch.object(api_credit.os, "fsync",
                               recording_fsync(synced)):
            api_credit.poison(self.ledger, "why")

        self.assertEqual(synced, [self.ledger + api_credit.POISON_SUFFIX,
                                  *up_to_root(self.ledger)])

    def assert_synced_up_from_the_real_path(self, ledger):
        synced = []
        with mock.patch.object(api_credit.os, "fsync",
                               recording_fsync(synced)):
            api_credit.reserve(ledger, at("2026-11-08T01:00:00Z"), "m", 1.0,
                               "r", "id-1")

        real = os.path.realpath(ledger)
        self.assertEqual(synced, [real, *up_to_root(real)])

    def test_a_path_that_starts_with_two_slashes_ends_at_the_root(self):
        # abspath keeps a leading "//" (POSIX leaves it to the system), and
        # dirname("//") is "//": a walk of the absolute path that waited for
        # "/" never ended. realpath gives one leading slash.
        self.assert_synced_up_from_the_real_path("/" + self.ledger)

    def test_a_symlinked_directory_syncs_up_from_its_target(self):
        # The directory entry of the link's target is in the target's
        # parent, which the link's own path does not pass through.
        base = os.path.dirname(self.ledger)
        os.makedirs(os.path.join(base, "a", "real"))
        os.mkdir(os.path.join(base, "b"))
        os.symlink(os.path.join("..", "a", "real"),
                   os.path.join(base, "b", "link"))

        self.assert_synced_up_from_the_real_path(
            os.path.join(base, "b", "link", "ledger.jsonl"))


class PoisonTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")

    def test_a_ledger_is_not_poisoned_until_it_is(self):
        self.assertIsNone(api_credit.poisoned(self.ledger))

        api_credit.poison(self.ledger, "a ledger write failed")

        self.assertEqual(api_credit.poisoned(self.ledger),
                         "a ledger write failed")

    def test_the_first_reason_is_kept(self):
        api_credit.poison(self.ledger, "first")
        api_credit.poison(self.ledger, "second")

        self.assertEqual(api_credit.poisoned(self.ledger), "first")

    def test_a_short_marker_write_is_an_error(self):
        with mock.patch.object(api_credit.os, "write", return_value=0):
            with self.assertRaises(api_credit.CreditError):
                api_credit.poison(self.ledger, "first")


class RunSpentTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")

    def write(self, *rows):
        with open(self.ledger, "w", encoding="utf-8") as out:
            for row in rows:
                out.write(json.dumps(row) + "\n")

    def test_it_sums_one_runs_costs_and_its_open_reservations(self):
        when = "2026-11-08T00:00:00Z"
        self.write(
            {"when": when, "reserve_usd": 3.0, "run": "a", "id": "r1"},
            {"when": when, "cost_usd": 1.5, "run": "a", "settles": "r1"},
            {"when": when, "reserve_usd": 2.0, "run": "a", "id": "r2"},
            {"when": when, "cost_usd": 4.0, "run": "b"})

        self.assertEqual(api_credit.run_spent(self.ledger, "a"), 3.5)
        self.assertEqual(api_credit.run_spent(self.ledger, "b"), 4.0)
        self.assertEqual(api_credit.run_spent(self.ledger, "c"), 0.0)

    def test_an_empty_reservation_id_is_settled_like_any_other(self):
        when = "2026-11-08T00:00:00Z"
        self.write(
            {"when": when, "reserve_usd": 3.0, "run": "a", "id": ""},
            {"when": when, "cost_usd": 1.5, "run": "a", "settles": ""})

        self.assertEqual(api_credit.run_spent(self.ledger, "a"), 1.5)

    def test_a_missing_ledger_is_zero(self):
        self.assertEqual(api_credit.run_spent(self.ledger, "a"), 0.0)

    def test_a_row_that_is_not_a_cost_is_an_error(self):
        with open(self.ledger, "w", encoding="utf-8") as out:
            out.write("not json\n")

        with self.assertRaises(api_credit.CreditError):
            api_credit.run_spent(self.ledger, "a")

    def test_a_torn_row_written_after_the_first_read_is_an_error(self):
        # The proxy appends under the exclusive lock; run_spent reads once,
        # under the shared one, so no write can land between two reads. With
        # a ledger the validating read passes and the second read does not,
        # the error is still a CreditError, which foreman handles.
        with open(self.ledger, "w", encoding="utf-8") as out:
            out.write('{"when": "2026-11-08T00:00:00Z", "cost_us')

        with mock.patch.object(api_credit, "read_rows",
                               return_value=([], {}, set())):
            with self.assertRaises(api_credit.CreditError):
                api_credit.run_spent(self.ledger, "a")

    def test_run_spent_waits_for_a_writer_holding_the_exclusive_lock(self):
        seen = []
        real = api_credit.locked

        def locked(path, shared=False):
            seen.append(shared)
            return real(path, shared=shared)

        with mock.patch.object(api_credit, "locked", locked):
            api_credit.run_spent(self.ledger, "a")

        self.assertEqual(seen, [True])


class HandReadNamedTest(unittest.TestCase):
    """Every refusal that sends the maintainer to read the Console names
    api_credit.HAND_READ, the one command a Bazel target runs (F1218)."""

    WINDOW = (at("2026-11-07T01:46:14Z"), at("2026-12-10T00:00:00Z"))

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")

    def refusal(self, call, *args):
        with self.assertRaises(api_credit.CreditError) as caught:
            call(*args)
        return str(caught.exception)

    def test_no_reading_file_names_it(self):
        text = self.refusal(api_credit.reading, self.ledger)

        self.assertIn(api_credit.HAND_READ, text)

    def test_a_reading_older_than_the_window_names_it(self):
        api_credit.write_window(self.ledger, *self.WINDOW)
        with open(self.ledger + api_credit.READING_SUFFIX, "w",
                  encoding="utf-8") as f:
            f.write('{"left_micro": 1, "read_at": "2026-11-06T00:00:00Z"}\n')

        text = self.refusal(api_credit.remaining_micro, self.ledger,
                            at("2026-11-08T14:00:00Z"))

        self.assertIn(api_credit.HAND_READ, text)

    def test_no_window_file_names_it(self):
        text = self.refusal(api_credit.window, self.ledger)

        self.assertIn(api_credit.HAND_READ, text)

    def test_a_time_outside_the_window_names_it(self):
        api_credit.write_window(self.ledger, *self.WINDOW)

        text = self.refusal(api_credit.period, self.ledger,
                            at("2026-12-10T00:00:00Z"))

        self.assertIn(api_credit.HAND_READ, text)

    def test_the_measuring_instruction_names_it(self):
        self.assertIn(api_credit.HAND_READ,
                      api_credit.unmeasured_text(self.ledger))

    def test_a_reading_with_no_grant_names_it(self):
        api_credit.record_reading(self.ledger, *self.WINDOW, 100_000_000,
                                  at("2026-11-07T02:00:00Z"))
        out, err = io.StringIO(), io.StringIO()

        code = api_credit.main(
            ["read", "--ledger", self.ledger, "--now",
             "2026-11-20T00:00:00Z"], stdout=out, stderr=err)

        self.assertEqual(code, 1)
        self.assertIn("no grant", err.getvalue())
        self.assertIn(api_credit.HAND_READ, err.getvalue())


class MainTest(unittest.TestCase):

    def run_main(self, ledger, *args, now="2026-11-20T00:00:00Z"):
        out, err = io.StringIO(), io.StringIO()
        code = api_credit.main(
            ["read", "--ledger", ledger, "--now", now] + list(args),
            stdout=out, stderr=err)
        return code, out.getvalue(), err.getvalue()

    def test_read_prints_the_percent_used_and_the_reset(self):
        with tempfile.TemporaryDirectory() as tmp:
            ledger = os.path.join(tmp, "l.jsonl")
            api_credit.record_reading(
                ledger, at("2026-11-07T01:46:14Z"), at("2026-12-10T00:00:00Z"),
                200_000_000, at("2026-11-07T02:00:00Z"), 200_000_000)
            api_credit.record(ledger, at("2026-11-08T00:00:00Z"), "m", 50.0,
                              "r")

            code, out, _ = self.run_main(ledger)

        self.assertEqual(code, 0)
        self.assertEqual(
            out, "month  25.0% used  resets 2026-12-10T00:00:00Z\n")

    def test_read_with_no_recorded_window_is_no_answer(self):
        with tempfile.TemporaryDirectory() as tmp:
            ledger = os.path.join(tmp, "l.jsonl")

            code, out, err = self.run_main(ledger)

        self.assertEqual(code, 1)
        self.assertEqual(out, "")
        self.assertIn("unknown", err)

    def test_a_bad_ledger_exits_one_and_says_why(self):
        with tempfile.TemporaryDirectory() as tmp:
            ledger = os.path.join(tmp, "l.jsonl")
            api_credit.write_window(ledger, at("2026-11-07T01:46:14Z"),
                                    at("2026-12-10T00:00:00Z"))
            with open(ledger, "w", encoding="utf-8") as out:
                out.write("garbage\n")

            code, out, err = self.run_main(ledger)

        self.assertEqual(code, 1)
        self.assertEqual(out, "")
        self.assertIn("api_credit:", err)
        self.assertNotIn("unknown", err)

    def test_a_poisoned_ledger_exits_one_and_says_why(self):
        with tempfile.TemporaryDirectory() as tmp:
            ledger = os.path.join(tmp, "l.jsonl")
            api_credit.poison(ledger, "a reply cost more than its reserve")

            code, out, err = self.run_main(ledger)

        self.assertEqual(code, 1)
        self.assertEqual(out, "")
        self.assertIn("a reply cost more than its reserve", err)

    def test_the_command_line_has_no_record_command(self):
        # The proxy is the ledger's only writer (it charges each reply);
        # a second writer would count a run's cost twice.
        out, err = io.StringIO(), io.StringIO()

        code = api_credit.main(
            ["record", "--model", "m", "--cost-usd", "1", "--run", "r"],
            stdout=out, stderr=err)

        self.assertNotEqual(code, 0)


if __name__ == "__main__":
    unittest.main()
