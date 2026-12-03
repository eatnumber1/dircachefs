# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for ollama_meter.py; no test reaches the network."""

import io
import json
import os
import tempfile
import unittest

import ollama_meter

KEY = "0123456789abcdef0123456789abcdef.SECRETSECRETSECRET0000"


def body(balance=60, allowance=60, until="2026-12-04T17:17:55Z"):
    """A reply shaped as the live one of 2026-11-04."""
    return json.dumps({
        "included": {
            "balance_usd": balance,
            "allowance_usd": allowance,
            "period": {"from": "2026-11-04T17:17:55Z", "until": until},
        },
        "purchased": {"balance_usd": 0},
    })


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
        path = os.path.join(tmp.name, "ollama.key")
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        return path

    def good(self):
        return self.write(KEY + "\n")


class ReadStatusTest(KeyFile):

    def test_percent_used_is_the_spent_share_of_the_allowance(self):
        used, _ = ollama_meter.read_status(
            self.good(), FakeOpener(body(balance=45, allowance=60)))
        self.assertEqual(used, 25.0)

    def test_an_untouched_allowance_reads_zero(self):
        used, _ = ollama_meter.read_status(
            self.good(), FakeOpener(body()))
        self.assertEqual(used, 0.0)

    def test_the_reset_is_the_period_end(self):
        _, resets = ollama_meter.read_status(
            self.good(), FakeOpener(body()))
        self.assertEqual(resets, "2026-12-04T17:17:55Z")

    def test_the_key_goes_as_a_bearer_to_the_balance_endpoint(self):
        opener = FakeOpener(body())
        ollama_meter.read_status(self.good(), opener)
        request, timeout = opener.requests[0]
        self.assertEqual(request.full_url, "https://ollama.com/api/balance")
        self.assertEqual(request.get_header("Authorization"),
                         "Bearer " + KEY)
        self.assertIsNone(request.data)
        self.assertEqual(timeout, ollama_meter.TIMEOUT_S)

    def test_a_balance_outside_the_allowance_is_refused(self):
        for balance in (-1, 61):
            with self.subTest(balance=balance):
                with self.assertRaises(ollama_meter.OllamaMeterError):
                    ollama_meter.read_status(
                        self.good(), FakeOpener(body(balance=balance)))

    def test_a_zero_allowance_is_refused(self):
        with self.assertRaises(ollama_meter.OllamaMeterError):
            ollama_meter.read_status(
                self.good(), FakeOpener(body(balance=0, allowance=0)))

    def test_a_value_that_is_not_a_number_is_refused(self):
        for bad in ("60", True, None):
            with self.subTest(bad=bad):
                with self.assertRaises(ollama_meter.OllamaMeterError):
                    ollama_meter.read_status(
                        self.good(), FakeOpener(body(balance=bad)))

    def test_a_reset_that_is_not_a_utc_time_is_refused(self):
        for bad in ("soon", "2026-12-04", None):
            with self.subTest(bad=bad):
                with self.assertRaises(ollama_meter.OllamaMeterError):
                    ollama_meter.read_status(
                        self.good(), FakeOpener(body(until=bad)))

    def test_a_reply_of_another_shape_is_refused(self):
        for text in ("not json", "[]", '{"included": 3}', "{}"):
            with self.assertRaises(ollama_meter.OllamaMeterError, msg=text):
                ollama_meter.read_status(self.good(), FakeOpener(text))

    def test_a_malformed_key_file_is_refused_without_naming_the_key(self):
        for text in ("", "has space\n", KEY + "\nsecond line\n",
                     KEY + "\u00e9\n"):
            path = self.write(text)
            with self.assertRaises(ollama_meter.OllamaMeterError) as e:
                ollama_meter.read_status(path, FakeOpener(body()))
            self.assertNotIn(KEY, str(e.exception))
            self.assertNotIn("has space", str(e.exception))

    def test_a_missing_key_file_is_refused(self):
        with self.assertRaises(ollama_meter.OllamaMeterError):
            ollama_meter.read_status("/nonexistent/ollama.key",
                                     FakeOpener(body()))

    def test_a_transport_error_does_not_echo_the_request(self):
        opener = FakeOpener(error=OSError("boom " + KEY))
        with self.assertRaises(ollama_meter.OllamaMeterError) as e:
            ollama_meter.read_status(self.good(), opener)
        self.assertNotIn(KEY, str(e.exception))
        self.assertIn("OSError", str(e.exception))


class MainTest(KeyFile):

    def run_main(self, argv=(), opener=None, key=None):
        out, err = io.StringIO(), io.StringIO()
        code = ollama_meter.main(
            list(argv), key=key or self.good(),
            opener=opener or FakeOpener(body(balance=45)),
            stdout=out, stderr=err)
        return code, out.getvalue(), err.getvalue()

    def test_prints_one_month_line(self):
        code, out, err = self.run_main()
        self.assertEqual(code, 0)
        self.assertEqual(
            out, "month  25.0% used  resets 2026-12-04T17:17:55Z\n")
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
