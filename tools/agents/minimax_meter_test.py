# SPDX-License-Identifier: MIT
"""Tests for minimax_meter.py; no test reaches the network."""

import io
import json
import os
import tempfile
import unittest

import minimax_meter

KEY = "sk-cp-SECRETSECRETSECRETSECRETSECRETSECRETSECRET00"


def body(entries=None, code=0):
    """A reply shaped as the live one of 2026-11-04 (percent fields only)."""
    if entries is None:
        entries = [{
            "start_time": 1793764569331,
            "end_time": 1793782569331,
            "remains_time": 17634282,
            "current_interval_total_count": 0,
            "current_interval_usage_count": 0,
            "model_name": "general",
            "current_weekly_total_count": 0,
            "current_weekly_usage_count": 0,
            "weekly_start_time": 1793764569331,
            "weekly_end_time": 1794369369331,
            "weekly_remains_time": 604434282,
            "current_interval_status": 1,
            "current_interval_remaining_percent": 99,
            "current_weekly_status": 1,
            "current_weekly_remaining_percent": 96,
        }]
    return json.dumps({"model_remains": entries,
                       "base_resp": {"status_code": code,
                                     "status_msg": "success"}})


class FakeResponse(io.BytesIO):

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        return False


class FakeOpener:
    """Records the request; answers with `text` or raises `error`."""

    def __init__(self, text=None, error=None):
        self.text = text
        self.error = error
        self.requests = []

    def __call__(self, request, timeout=None):
        self.requests.append((request, timeout))
        if self.error:
            raise self.error
        return FakeResponse(self.text.encode())


class KeyFile(unittest.TestCase):

    def write(self, text):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        path = os.path.join(tmp.name, "minimax.key")
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        return path

    def good(self):
        return self.write(KEY + "\n")


class ReadStatusTest(KeyFile):

    def test_percent_used_is_one_hundred_less_the_reported_remaining(self):
        status = minimax_meter.read_status(
            self.good(), FakeOpener(body()))
        self.assertEqual(status["five-hour"][0], 1.0)
        self.assertEqual(status["week"][0], 4.0)

    def test_resets_are_the_windows_end_times_in_utc_seconds(self):
        status = minimax_meter.read_status(
            self.good(), FakeOpener(body()))
        self.assertEqual(status["five-hour"][1], "2026-11-04T08:56:09Z")
        self.assertEqual(status["week"][1], "2026-11-11T03:56:09Z")

    def test_the_key_goes_as_a_bearer_to_the_documented_endpoint(self):
        opener = FakeOpener(body())
        minimax_meter.read_status(self.good(), opener)
        request, timeout = opener.requests[0]
        self.assertEqual(request.full_url,
                         "https://www.minimax.io/v1/token_plan/remains")
        self.assertEqual(request.get_header("Authorization"),
                         "Bearer " + KEY)
        self.assertIsNone(request.data)
        self.assertEqual(timeout, minimax_meter.TIMEOUT_S)

    def test_the_general_entry_is_the_plan_among_per_model_entries(self):
        other = json.loads(body())["model_remains"][0]
        other["model_name"] = "video"
        other["current_interval_remaining_percent"] = 10
        entries = [other, json.loads(body())["model_remains"][0]]
        status = minimax_meter.read_status(
            self.good(), FakeOpener(body(entries)))
        self.assertEqual(status["five-hour"][0], 1.0)

    def test_no_general_entry_is_refused(self):
        entries = json.loads(body())["model_remains"]
        entries[0]["model_name"] = "video"
        with self.assertRaises(minimax_meter.MiniMaxMeterError):
            minimax_meter.read_status(
                self.good(), FakeOpener(body(entries)))

    def test_a_failure_status_in_the_reply_is_refused(self):
        with self.assertRaises(minimax_meter.MiniMaxMeterError) as e:
            minimax_meter.read_status(
                self.good(), FakeOpener(body(code=1004)))
        self.assertIn("1004", str(e.exception))

    def test_a_non_ascii_key_file_is_refused_as_malformed(self):
        path = self.write(KEY + "\u00e9\n")
        with self.assertRaises(minimax_meter.MiniMaxMeterError) as e:
            minimax_meter.read_status(path, FakeOpener(body()))
        self.assertIn("not one line", str(e.exception))
        self.assertNotIn(KEY, str(e.exception))

    def test_a_percent_that_is_not_a_number_is_refused(self):
        for bad in ("96", True, None):
            entries = json.loads(body())["model_remains"]
            entries[0]["current_weekly_remaining_percent"] = bad
            with self.subTest(bad=bad):
                with self.assertRaises(minimax_meter.MiniMaxMeterError):
                    minimax_meter.read_status(
                        self.good(), FakeOpener(body(entries)))

    def test_a_percent_outside_zero_to_one_hundred_is_refused(self):
        entries = json.loads(body())["model_remains"]
        entries[0]["current_weekly_remaining_percent"] = 140
        with self.assertRaises(minimax_meter.MiniMaxMeterError):
            minimax_meter.read_status(
                self.good(), FakeOpener(body(entries)))

    def test_a_reply_of_another_shape_is_refused(self):
        for text in ("not json", "[]", '{"model_remains": 3}', "{}"):
            with self.assertRaises(minimax_meter.MiniMaxMeterError, msg=text):
                minimax_meter.read_status(self.good(), FakeOpener(text))

    def test_a_malformed_key_file_is_refused_without_naming_the_key(self):
        for text in ("", "not-a-minimax-key\n", KEY + "\nsecond line\n"):
            path = self.write(text)
            with self.assertRaises(minimax_meter.MiniMaxMeterError) as e:
                minimax_meter.read_status(path, FakeOpener(body()))
            self.assertNotIn("not-a-minimax-key", str(e.exception))
            self.assertNotIn(KEY, str(e.exception))

    def test_a_missing_key_file_is_refused(self):
        with self.assertRaises(minimax_meter.MiniMaxMeterError):
            minimax_meter.read_status("/nonexistent/minimax.key",
                                      FakeOpener(body()))

    def test_a_transport_error_does_not_echo_the_request(self):
        opener = FakeOpener(error=OSError("boom " + KEY))
        with self.assertRaises(minimax_meter.MiniMaxMeterError) as e:
            minimax_meter.read_status(self.good(), opener)
        self.assertNotIn(KEY, str(e.exception))
        self.assertIn("OSError", str(e.exception))


class MainTest(KeyFile):

    def run_main(self, argv=(), opener=None, key=None):
        out, err = io.StringIO(), io.StringIO()
        code = minimax_meter.main(
            list(argv), key=key or self.good(),
            opener=opener or FakeOpener(body()), stdout=out, stderr=err)
        return code, out.getvalue(), err.getvalue()

    def test_prints_one_line_per_window_in_the_go_meter_shape(self):
        code, out, err = self.run_main()
        self.assertEqual(code, 0)
        self.assertEqual(out, "five-hour  1.0% used  resets "
                              "2026-11-04T08:56:09Z\n"
                              "week  4.0% used  resets "
                              "2026-11-11T03:56:09Z\n")
        self.assertEqual(err, "")

    def test_no_output_holds_the_key(self):
        _, out, err = self.run_main()
        self.assertNotIn(KEY, out + err)
        code, out, err = self.run_main(
            opener=FakeOpener(error=OSError(KEY)))
        self.assertEqual(code, 1)
        self.assertNotIn(KEY, out + err)

    def test_arguments_are_a_usage_error(self):
        code, out, err = self.run_main(["--json"])
        self.assertEqual(code, 2)
        self.assertEqual(out, "")
        self.assertIn("usage", err)

    def test_help_prints_usage_and_succeeds(self):
        code, out, err = self.run_main(["--help"])
        self.assertEqual(code, 0)
        self.assertIn("usage", out)
        self.assertEqual(err, "")


if __name__ == "__main__":
    unittest.main()
