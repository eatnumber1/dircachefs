# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for cloudflare_meter.py; no test reaches the network."""

import datetime
import io
import json
import os
import tempfile
import unittest
import urllib.error

import cloudflare_meter

TOKEN = "cfat_SECRETSECRETSECRETSECRETSECRETSECRETSECRET00"
ACCOUNT = "0123456789abcdef0123456789abcdef"
NOW = datetime.datetime(2026, 11, 2, 7, 0, tzinfo=datetime.timezone.utc)


def body(groups):
    return json.dumps({"data": {"viewer": {"accounts": [
        {"aiInferenceAdaptiveGroups": groups}]}}, "errors": None})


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


class ConfigFile(unittest.TestCase):

    def write(self, text):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        path = os.path.join(tmp.name, "cloudflare.toml")
        with open(path, "w") as f:
            f.write(text)
        return path

    def good(self):
        return self.write('token = "%s"\naccount_id = "%s"\n'
                          % (TOKEN, ACCOUNT))


class ReadStatusTest(ConfigFile):

    def read(self, groups, **kwargs):
        opener = FakeOpener(body(groups))
        status = cloudflare_meter.read_status(
            self.good(), NOW, opener, **kwargs)
        return status, opener

    def test_sums_todays_neurons_against_the_free_allowance(self):
        status, _ = self.read([{"sum": {"totalNeurons": 1483.1758}}])
        self.assertEqual(status.used, 1483.1758)
        self.assertEqual(status.limit, 10000)
        self.assertAlmostEqual(status.percent, 14.831758)

    def test_resets_at_the_next_utc_midnight(self):
        status, _ = self.read([])
        self.assertEqual(status.resets, "2026-11-03T00:00:00Z")

    def test_no_rows_today_is_zero_used(self):
        status, _ = self.read([])
        self.assertEqual(status.used, 0)

    def test_sends_the_token_as_a_bearer_and_asks_for_today_only(self):
        _, opener = self.read([])
        request, timeout = opener.requests[0]
        self.assertEqual(request.get_header("Authorization"),
                         "Bearer " + TOKEN)
        self.assertEqual(request.full_url,
                         "https://api.cloudflare.com/client/v4/graphql")
        sent = json.loads(request.data)["query"]
        self.assertIn(ACCOUNT, sent)
        self.assertIn('date_geq:"2026-11-02"', sent)
        self.assertEqual(timeout, cloudflare_meter.TIMEOUT_S)

    def test_the_percent_is_capped_at_100(self):
        status, _ = self.read([{"sum": {"totalNeurons": 12000}}])
        self.assertEqual(status.percent, 100.0)


class FailureTest(ConfigFile):

    def fail(self, path, opener):
        with self.assertRaises(cloudflare_meter.CloudflareMeterError) as ctx:
            cloudflare_meter.read_status(path, NOW, opener)
        message = str(ctx.exception)
        self.assertNotIn(TOKEN, message)
        self.assertNotIn(ACCOUNT, message)
        return message

    def test_a_missing_file_is_an_error(self):
        self.fail("/nonexistent/cloudflare.toml", FakeOpener(body([])))

    def test_a_token_that_is_not_a_token_is_refused_unnamed(self):
        path = self.write('token = "%s"\naccount_id = "%s"\n'
                          % (ACCOUNT, TOKEN))
        self.fail(path, FakeOpener(body([])))

    def test_a_missing_key_is_an_error(self):
        self.fail(self.write('token = "%s"\n' % TOKEN),
                  FakeOpener(body([])))

    def test_graphql_errors_are_an_error_not_zero(self):
        text = json.dumps({"data": None, "errors": [{"message": TOKEN}]})
        self.fail(self.good(), FakeOpener(text))

    def test_a_response_of_another_shape_is_an_error(self):
        self.fail(self.good(), FakeOpener(json.dumps({"data": {}})))

    def test_a_row_without_a_neuron_total_is_an_error(self):
        self.fail(self.good(), FakeOpener(body([{"sum": {}}])))

    def test_not_json_is_an_error(self):
        self.fail(self.good(), FakeOpener("<html>"))

    def test_a_transport_failure_does_not_echo_the_request(self):
        self.fail(self.good(), FakeOpener(error=OSError(TOKEN)))


class NothingSecretIsPrintedTest(ConfigFile):
    """No output of the program holds the token or the account id."""

    def run_main(self, config, opener):
        out, err = io.StringIO(), io.StringIO()
        code = cloudflare_meter.main(
            [], config=config, now=NOW, opener=opener, stdout=out, stderr=err)
        return code, out.getvalue() + err.getvalue()

    def check(self, config, opener, code):
        got, text = self.run_main(config, opener)
        self.assertEqual(got, code)
        self.assertNotIn(TOKEN, text)
        self.assertNotIn(ACCOUNT, text)
        self.assertNotIn("Bearer", text)

    def test_success(self):
        self.check(self.good(), FakeOpener(body([])), 0)

    def test_graphql_errors_that_echo_the_token(self):
        text = json.dumps({"data": None, "errors": [{"message": TOKEN}]})
        self.check(self.good(), FakeOpener(text), 1)

    def test_transport_errors_that_echo_the_token(self):
        self.check(self.good(), FakeOpener(error=OSError(TOKEN)), 1)

    def test_http_errors_whose_body_echoes_the_token(self):
        error = urllib.error.HTTPError(
            "https://x", 400, TOKEN, {}, io.BytesIO(TOKEN.encode()))
        self.check(self.good(), FakeOpener(error=error), 1)

    def test_a_reply_body_that_is_not_json_and_holds_the_token(self):
        self.check(self.good(), FakeOpener("oops " + TOKEN), 1)

    def test_a_bad_file_holding_the_token_under_the_wrong_key(self):
        path = self.write('token = "%s"\naccount_id = "%s"\n'
                          % (ACCOUNT, TOKEN))
        self.check(path, FakeOpener(body([])), 1)

    def test_the_request_is_not_visible_in_the_error(self):
        opener = FakeOpener(error=ValueError("headers: Bearer " + TOKEN))
        self.check(self.good(), opener, 1)


class MainTest(ConfigFile):

    def test_prints_one_window_line(self):
        out = io.StringIO()
        code = cloudflare_meter.main(
            [], config=self.good(), now=NOW,
            opener=FakeOpener(body([{"sum": {"totalNeurons": 2500}}])),
            stdout=out, stderr=io.StringIO())
        self.assertEqual(code, 0)
        self.assertEqual(out.getvalue(),
                         "daily  25.0% used  resets 2026-11-03T00:00:00Z\n")

    def test_a_failure_prints_the_reason_on_stderr_and_exits_1(self):
        err = io.StringIO()
        code = cloudflare_meter.main(
            [], config="/nonexistent/x.toml", now=NOW,
            opener=FakeOpener(body([])), stdout=io.StringIO(), stderr=err)
        self.assertEqual(code, 1)
        self.assertIn("cloudflare_meter:", err.getvalue())


if __name__ == "__main__":
    unittest.main()
