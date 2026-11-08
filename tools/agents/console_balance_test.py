# SPDX-License-Identifier: MIT
"""Tests for console_balance.py: the Console billing page, read with russ's
own cookies (plan step F633). No test reaches the network or holds a real
cookie."""

import datetime
import io
import json
import os
import tempfile
import unittest
from unittest import mock
import urllib.error

import api_audit
import api_credit
import console_balance
import hermetic_home

SECRET = "sessionKey=SECRETVALUE123; other=OTHERSECRET456"
NETSCAPE = (
    "# Netscape HTTP Cookie File\n"
    ".console.anthropic.com\tTRUE\t/\tTRUE\t0\tsessionKey\tSECRETVALUE123\n"
    ".platform.claude.com\tTRUE\t/\tTRUE\t0\tother\tOTHERSECRET456\n"
    ".claude.com\tTRUE\t/\tTRUE\t0\tlastActiveOrg\tORG1\n"
    ".example.org\tTRUE\t/\tTRUE\t0\tforeign\tFOREIGNSECRET\n"
    "#HttpOnly_.console.anthropic.com\tTRUE\t/\tTRUE\t0\thttponly\tHO789\n")

setUpModule = hermetic_home.set_up_module
tearDownModule = hermetic_home.tear_down_module


def write(directory, text, mode=0o600):
    path = os.path.join(directory, "cookies")
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)
    os.chmod(path, mode)
    return path


class LoadCookiesTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)

    def test_a_raw_cookie_header_is_used_as_it_is(self):
        path = write(self.dir.name, "Cookie: " + SECRET + "\n")

        self.assertEqual(console_balance.load_cookies(path), SECRET)
        path = write(self.dir.name, SECRET + "\n")
        self.assertEqual(console_balance.load_cookies(path), SECRET)

    def test_a_netscape_file_keeps_only_the_consoles_cookies(self):
        path = write(self.dir.name, NETSCAPE)

        header = console_balance.load_cookies(path)

        self.assertEqual(
            header,
            "sessionKey=SECRETVALUE123; other=OTHERSECRET456; "
            "lastActiveOrg=ORG1; "
            "httponly=HO789")
        self.assertNotIn("FOREIGN", header)

    def test_a_file_others_can_read_is_refused(self):
        path = write(self.dir.name, SECRET, mode=0o644)

        with self.assertRaises(console_balance.BalanceError) as caught:
            console_balance.load_cookies(path)

        self.assertIn("mode", str(caught.exception))
        self.assertNotIn("SECRETVALUE", str(caught.exception))

    def test_a_missing_or_empty_file_is_no_answer_without_the_content(self):
        with self.assertRaises(console_balance.BalanceError):
            console_balance.load_cookies(
                os.path.join(self.dir.name, "absent"))
        path = write(self.dir.name, "# nothing here\n")
        with self.assertRaises(console_balance.BalanceError):
            console_balance.load_cookies(path)


class FakeResponse(io.BytesIO):
    def __init__(self, body, url, content_type="application/json"):
        super().__init__(body.encode())
        self.url = url
        self.headers = {"Content-Type": content_type}

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        return False


URL = "https://console.anthropic.com/api/organizations/x/billing"


class FetchTest(unittest.TestCase):

    def opener(self, response=None, error=None, seen=None):
        def open_(request, timeout):
            if seen is not None:
                seen.append(request)
            if error:
                raise error
            return response
        return open_

    def test_the_request_carries_the_cookies_and_nothing_prints_them(self):
        seen = []
        body = console_balance.fetch(
            URL, SECRET, self.opener(FakeResponse('{"a": 1}', URL),
                                     seen=seen))

        self.assertEqual(body, '{"a": 1}')
        self.assertEqual(seen[0].get_header("Cookie"), SECRET)
        self.assertEqual(seen[0].full_url, URL)

    def test_an_unauthorized_reply_is_an_expired_session(self):
        for code in (401, 403):
            error = urllib.error.HTTPError(URL, code, "no", {}, None)
            with self.assertRaises(console_balance.SessionExpired):
                console_balance.fetch(URL, SECRET, self.opener(error=error))

    def test_a_redirect_to_login_or_html_is_an_expired_session(self):
        login = FakeResponse('{"a": 1}', "https://console.anthropic.com/login")
        page = FakeResponse("<html>sign in</html>", URL, "text/html")
        for response in (login, page):
            with self.assertRaises(console_balance.SessionExpired):
                console_balance.fetch(URL, SECRET,
                                      self.opener(response=response))

    def test_another_http_error_is_a_failed_read_not_an_expired_session(self):
        error = urllib.error.HTTPError(URL, 500, "no", {}, None)

        with self.assertRaises(console_balance.BalanceError) as caught:
            console_balance.fetch(URL, SECRET, self.opener(error=error))

        self.assertNotIsInstance(
            caught.exception, console_balance.SessionExpired)
        self.assertIn("500", str(caught.exception))

    def test_a_failed_request_names_the_type_not_the_request(self):
        with self.assertRaises(console_balance.BalanceError) as caught:
            console_balance.fetch(
                URL, SECRET, self.opener(error=urllib.error.URLError(SECRET)))

        self.assertNotIn("SECRETVALUE", str(caught.exception))
        self.assertIn("URLError", str(caught.exception))


ORG = "00000000-0000-4000-8000-0000000000aa"
COOKIES = "sessionKey=SECRETVALUE123; lastActiveOrg=" + ORG

# The shape of the Console's prepaid/credits reply, every id and amount
# replaced.
REPLY = {
    "amount": 18734,
    "amount_without_scoped_credits": 1234,
    "tranches": [{"remaining_amount_minor_units": 1234,
                  "expires_at": "2027-11-01T00:00:00Z"}],
    "promo_tranches": [{
        "id": "00000000-0000-4000-8000-000000000001",
        "remaining_amount_minor_units": 17500,
        "granted_amount_minor_units": 20000,
        "granted_at": "2026-11-07T01:00:00Z",
        "expires_at": "2026-12-10T00:00:00Z",
        "scope": "api", "name": "API credit"}],
}


class ParseBalanceTest(unittest.TestCase):

    def test_the_promotional_tranche_is_the_pool(self):
        reading = console_balance.parse_balance(json.dumps(REPLY))

        self.assertAlmostEqual(reading["used_pct"], 12.5)
        self.assertEqual(reading["left"], 175.0)
        self.assertEqual(reading["granted"], 200.0)
        self.assertEqual(reading["resets"], "2026-12-10T00:00:00Z")
        self.assertEqual(reading["purchased"], 12.34)

    def test_the_earliest_expiring_tranches_make_the_pool(self):
        later = dict(REPLY["promo_tranches"][0],
                     expires_at="2027-01-10T00:00:00Z")
        body = dict(REPLY, promo_tranches=[later, REPLY["promo_tranches"][0]])

        reading = console_balance.parse_balance(json.dumps(body))

        self.assertEqual(reading["resets"], "2026-12-10T00:00:00Z")
        self.assertEqual(reading["granted"], 200.0)

    def test_a_reply_of_another_shape_is_refused(self):
        bad = ["not json", "[]", "{}",
               json.dumps(dict(REPLY, promo_tranches=[])),
               json.dumps(dict(REPLY, amount_without_scoped_credits="1"))]
        for text in bad:
            with self.assertRaises(console_balance.BalanceError):
                console_balance.parse_balance(text)

    def test_amounts_that_do_not_add_up_are_refused(self):
        tranche = dict(REPLY["promo_tranches"][0],
                       remaining_amount_minor_units=30000)
        with self.assertRaises(console_balance.BalanceError):
            console_balance.parse_balance(
                json.dumps(dict(REPLY, promo_tranches=[tranche])))


class OrgOfTest(unittest.TestCase):

    def test_the_org_is_the_last_active_one(self):
        self.assertEqual(console_balance.org_of(COOKIES), ORG)

    def test_cookies_without_one_are_refused(self):
        for cookies in ("a=b", "lastActiveOrg=../../x"):
            with self.assertRaises(console_balance.BalanceError):
                console_balance.org_of(cookies)


class MainTest(unittest.TestCase):

    def run_main(self, opener):
        with tempfile.TemporaryDirectory() as tmp:
            cookies = write(tmp, COOKIES)
            out, err = io.StringIO(), io.StringIO()
            code = console_balance.main(
                ["read", "--cookies", cookies], opener=opener, stdout=out,
                stderr=err,
                now=datetime.datetime(2026, 11, 7, 20, 0,
                                      tzinfo=datetime.timezone.utc))
        return code, out.getvalue(), err.getvalue()

    def test_a_reading_names_the_promotional_amount_left(self):
        seen = []

        def opener(request, timeout):
            seen.append(request.full_url)
            return FakeResponse(json.dumps(REPLY), request.full_url)

        code, out, err = self.run_main(opener)

        self.assertEqual(code, 0)
        self.assertEqual(err, "")
        self.assertEqual(seen, [console_balance.URL % ORG])
        self.assertIn("month  12.5% used  resets 2026-12-10T00:00:00Z", out)
        self.assertIn("promotional $175.00 left of $200.00", out)
        self.assertIn("purchased $12.34", out)
        self.assertEqual(
            out.splitlines()[2],
            "window 2026-11-07T01:00:00Z to 2026-12-10T00:00:00Z")
        self.assertNotIn("SECRETVALUE", out)

    def test_a_failed_read_exits_one_and_says_why(self):
        cases = {
            "an unreadable cookie file": (
                lambda tmp: os.path.join(tmp, "missing"),
                lambda request, timeout: FakeResponse(
                    json.dumps(REPLY), request.full_url), "cannot read"),
            "a reply of another shape": (
                lambda tmp: write(tmp, COOKIES),
                lambda request, timeout: FakeResponse(
                    "{}", request.full_url), "expected shape"),
            "a server error": (
                lambda tmp: write(tmp, COOKIES),
                lambda request, timeout: (_ for _ in ()).throw(
                    urllib.error.HTTPError(URL, 500, "no", {}, None)),
                "500"),
        }
        for name, (cookies, opener, message) in cases.items():
            with tempfile.TemporaryDirectory() as tmp:
                out, err = io.StringIO(), io.StringIO()
                code = console_balance.main(
                    ["read", "--cookies", cookies(tmp)], opener=opener,
                    stdout=out, stderr=err)

            self.assertEqual(code, 1, name)
            self.assertEqual(out.getvalue(), "", name)
            self.assertIn(message, err.getvalue(), name)
            self.assertNotIn("SECRETVALUE", err.getvalue(), name)

    def test_an_expired_session_is_loud_and_exits_two(self):
        error = urllib.error.HTTPError(URL, 401, "no", {}, None)

        code, out, err = self.run_main(
            lambda request, timeout: (_ for _ in ()).throw(error))

        self.assertEqual(code, 2)
        self.assertEqual(out, "")
        self.assertIn("SESSION EXPIRED", err)
        self.assertNotIn("SECRETVALUE", err)


class RecordTest(unittest.TestCase):
    """--record writes the credit's window and reconciles the ledger."""

    NOW = datetime.datetime(2026, 11, 7, 20, 0, tzinfo=datetime.timezone.utc)

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")
        self.cookies = write(self.dir.name, COOKIES)

    def record(self, reply=REPLY, error=None):
        def opener(request, timeout):
            if error:
                raise error
            return FakeResponse(json.dumps(reply), request.full_url)
        out, err = io.StringIO(), io.StringIO()
        code = console_balance.main(
            ["read", "--record", "--cookies", self.cookies,
             "--ledger", self.ledger],
            opener=opener, stdout=out, stderr=err, now=self.NOW)
        return code, out.getvalue(), err.getvalue()

    def test_the_window_is_the_tranches_grant_and_expiry(self):
        code, out, _ = self.record()

        self.assertEqual(code, 0)
        self.assertEqual(
            api_credit.window(self.ledger),
            (datetime.datetime(2026, 11, 7, 1, 0,
                               tzinfo=datetime.timezone.utc),
             datetime.datetime(2026, 12, 10, tzinfo=datetime.timezone.utc)))
        self.assertIn("recorded", out.splitlines()[2])

    def test_a_reading_below_the_ledger_lowers_what_it_believes_left(self):
        api_credit.write_window(
            self.ledger,
            datetime.datetime(2026, 11, 7, 1, 0,
                              tzinfo=datetime.timezone.utc),
            datetime.datetime(2026, 12, 10, tzinfo=datetime.timezone.utc))
        api_credit.record(self.ledger, datetime.datetime(
            2026, 11, 7, 10, 0, tzinfo=datetime.timezone.utc), "m", 5.0, "r")

        code, out, _ = self.record()

        self.assertEqual(code, 0)
        start, end = api_credit.period(self.ledger, self.NOW)
        # 175 left per the Console, less the margin: 25 spent by it, plus
        # the margin, of which 5 the ledger had.
        self.assertAlmostEqual(
            200.0 - api_credit.spent(self.ledger, start, end),
            175.0 - api_credit.MARGIN_MICRO / 1e6)
        self.assertIn("reconciled", out)

    def test_a_reading_above_the_ledger_changes_nothing(self):
        api_credit.write_window(
            self.ledger,
            datetime.datetime(2026, 11, 7, 1, 0,
                              tzinfo=datetime.timezone.utc),
            datetime.datetime(2026, 12, 10, tzinfo=datetime.timezone.utc))
        api_credit.record(self.ledger, datetime.datetime(
            2026, 11, 7, 10, 0, tzinfo=datetime.timezone.utc), "m", 90.0, "r")

        code, out, _ = self.record()

        self.assertEqual(code, 0)
        start, end = api_credit.period(self.ledger, self.NOW)
        self.assertAlmostEqual(api_credit.spent(self.ledger, start, end), 90.0)
        self.assertNotIn("reconciled", out)

    def test_a_grant_below_the_gates_ceiling_still_caps_the_ledger(self):
        # The proxy and the route gate on api_credit.CREDIT_USD, not on what
        # this Console grants: a grant of 100 with 100 left and an empty
        # ledger must leave the gates no more than 100 less the margin to
        # admit, not the 200 they would count against an empty ledger.
        reply = json.loads(json.dumps(REPLY))
        tranche = reply["promo_tranches"][0]
        tranche["granted_amount_minor_units"] = 10000
        tranche["remaining_amount_minor_units"] = 10000

        code, _, _ = self.record(reply)

        self.assertEqual(code, 0)
        start, end = api_credit.period(self.ledger, self.NOW)
        self.assertLessEqual(
            api_credit.CREDIT_USD - api_credit.spent(self.ledger, start, end),
            100.0 - api_credit.MARGIN_MICRO / 1e6 + 1e-6)

    def test_a_grant_above_the_gates_ceiling_changes_nothing_more(self):
        reply = json.loads(json.dumps(REPLY))
        tranche = reply["promo_tranches"][0]
        tranche["granted_amount_minor_units"] = 30000
        tranche["remaining_amount_minor_units"] = 30000

        code, out, _ = self.record(reply)

        self.assertEqual(code, 0)
        self.assertNotIn("reconciled", out)

    def test_a_date_that_does_not_exist_is_a_failed_read_not_a_traceback(self):
        for field, value in (("expires_at", "2026-13-10T00:00:00Z"),
                             ("granted_at", "2026-02-30T01:00:00Z")):
            reply = json.loads(json.dumps(REPLY))
            reply["promo_tranches"][0][field] = value

            code, out, err = self.record(reply)

            self.assertEqual(code, 1, field)
            self.assertEqual(out, "")
            self.assertIn("console_balance:", err)
            self.assertNotIn("Traceback", err)
        self.assertFalse(os.path.exists(
            self.ledger + api_credit.WINDOW_SUFFIX))

    def test_a_failed_correction_leaves_the_previous_window(self):
        before = (datetime.datetime(2026, 10, 1,
                                    tzinfo=datetime.timezone.utc),
                  datetime.datetime(2026, 11, 30,
                                    tzinfo=datetime.timezone.utc))
        api_credit.write_window(self.ledger, *before)
        api_credit.record(self.ledger, datetime.datetime(
            2026, 11, 7, 10, 0, tzinfo=datetime.timezone.utc), "m", 5.0, "r")

        with mock.patch.object(api_credit, "append",
                               side_effect=OSError("disk full")):
            code, _, err = self.record()

        self.assertEqual(code, 1)
        self.assertIn("cannot record", err)
        self.assertEqual(api_credit.window(self.ledger), before)

    def test_a_time_that_is_not_a_string_is_a_failed_read(self):
        for field, value in (("expires_at", None), ("expires_at", 12345),
                             ("granted_at", None), ("granted_at", 7)):
            reply = json.loads(json.dumps(REPLY))
            reply["promo_tranches"][0][field] = value

            code, out, err = self.record(reply)

            self.assertEqual(code, 1, (field, value))
            self.assertEqual(out, "")
            self.assertIn("console_balance:", err)
            self.assertNotIn("Traceback", err)

    def test_a_ledger_that_cannot_be_written_exits_one(self):
        self.ledger = os.path.join(self.cookies, "under-a-file", "ledger")

        code, out, err = self.record()

        self.assertEqual(code, 1)
        self.assertEqual(out, "")
        self.assertIn("cannot record", err)

    def test_an_expired_session_records_nothing(self):
        code, _, err = self.record(
            error=urllib.error.HTTPError(URL, 401, "no", {}, None))

        self.assertEqual(code, 2)
        self.assertIn("SESSION EXPIRED", err)
        self.assertFalse(os.path.exists(
            self.ledger + api_credit.WINDOW_SUFFIX))

    def test_without_record_the_ledger_is_untouched(self):
        out, err = io.StringIO(), io.StringIO()

        code = console_balance.main(
            ["read", "--cookies", self.cookies, "--ledger", self.ledger],
            opener=lambda request, timeout: FakeResponse(
                json.dumps(REPLY), request.full_url),
            stdout=out, stderr=err, now=self.NOW)

        self.assertEqual(code, 0)
        self.assertEqual(os.listdir(self.dir.name), ["cookies"])



class AuditCommandTest(unittest.TestCase):
    """audit compares the Console's drop with the ledger's cost."""

    NOW = datetime.datetime(2026, 11, 8, 12, 0, tzinfo=datetime.timezone.utc)

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")
        self.cookies = write(self.dir.name, COOKIES)
        self.minute = 0

    def reply(self, left_cents):
        promo = dict(REPLY["promo_tranches"][0],
                     remaining_amount_minor_units=left_cents)
        return dict(REPLY, promo_tranches=[promo])

    def audit(self, left_cents=None, error=None, body=None):
        self.minute += 1
        now = self.NOW + datetime.timedelta(minutes=self.minute)

        def opener(request, timeout):
            if error:
                raise error
            return FakeResponse(
                body if body is not None
                else json.dumps(self.reply(left_cents)), request.full_url)
        out, err = io.StringIO(), io.StringIO()
        code = console_balance.main(
            ["audit", "--cookies", self.cookies, "--ledger", self.ledger],
            opener=opener, stdout=out, stderr=err, now=now)
        return code, out.getvalue(), err.getvalue()

    def spend(self, dollars):
        api_credit.reserve(self.ledger, self.NOW, "m", 1.0, "r", "k%f" % dollars)
        api_credit.record(self.ledger, self.NOW, "m", dollars, "r",
                          settles="k%f" % dollars)

    def test_the_first_audit_is_a_baseline(self):
        code, out, err = self.audit(20000)

        self.assertEqual((code, err), (0, ""))
        self.assertIn("baseline", out)

    def test_a_matching_drop_is_ok(self):
        self.audit(20000)
        self.spend(0.19)

        code, out, _ = self.audit(19980)

        self.assertEqual(code, 0)
        self.assertIn("ok", out)
        self.assertIsNone(api_credit.poisoned(self.ledger))

    def test_a_drop_the_ledger_does_not_count_poisons_the_route(self):
        self.audit(20000)
        self.spend(0.10)

        code, _, err = self.audit(19950)

        self.assertEqual(code, 3)
        self.assertIn("fell by more than the ledger counts", err)
        self.assertIn("Console", api_credit.poisoned(self.ledger))

    def test_an_expired_session_leaves_the_run_unaudited(self):
        error = urllib.error.HTTPError(URL, 401, "no", {}, None)

        code, _, err = self.audit(error=error)

        self.assertEqual(code, 2)
        self.assertIn("SESSION EXPIRED", err)
        self.assertEqual(api_audit.load(self.ledger)["unaudited"], 1)

    def test_a_failed_read_leaves_the_run_unaudited(self):
        code, _, err = self.audit(body="not json")

        self.assertEqual(code, 1)
        self.assertEqual(api_audit.load(self.ledger)["unaudited"], 1)

    def test_an_audit_that_reads_clears_the_unaudited_count(self):
        self.audit(body="not json")
        self.audit(body="not json")
        self.assertEqual(api_audit.load(self.ledger)["unaudited"], 2)

        self.audit(20000)

        self.assertEqual(api_audit.load(self.ledger)["unaudited"], 0)

    def test_the_audit_writes_nothing_else_beside_the_ledger(self):
        self.audit(20000)

        self.assertEqual(sorted(os.listdir(self.dir.name)),
                         ["cookies", "ledger.jsonl.audit",
                          "ledger.jsonl.lock"])

if __name__ == "__main__":
    unittest.main()
