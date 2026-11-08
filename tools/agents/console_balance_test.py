# SPDX-License-Identifier: MIT
"""Tests for console_balance.py: the Console billing page, read with russ's
own cookies. No test reaches the network or holds a real cookie."""

import datetime
import io
import json
import os
import tempfile
import unittest
import urllib.error

import console_balance

SECRET = "sessionKey=SECRETVALUE123; other=OTHERSECRET456"
NETSCAPE = (
    "# Netscape HTTP Cookie File\n"
    ".console.anthropic.com\tTRUE\t/\tTRUE\t0\tsessionKey\tSECRETVALUE123\n"
    ".platform.claude.com\tTRUE\t/\tTRUE\t0\tother\tOTHERSECRET456\n"
    ".claude.com\tTRUE\t/\tTRUE\t0\tlastActiveOrg\tORG1\n"
    ".example.org\tTRUE\t/\tTRUE\t0\tforeign\tFOREIGNSECRET\n"
    "#HttpOnly_.console.anthropic.com\tTRUE\t/\tTRUE\t0\thttponly\tHO789\n")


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
            "sessionKey=SECRETVALUE123; other=OTHERSECRET456; lastActiveOrg=ORG1; "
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
        bad = ["not json", "[]", "{}", json.dumps(dict(REPLY, promo_tranches=[])),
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
        self.assertNotIn("SECRETVALUE", out)

    def test_an_expired_session_is_loud_and_exits_two(self):
        error = urllib.error.HTTPError(URL, 401, "no", {}, None)

        code, out, err = self.run_main(
            lambda request, timeout: (_ for _ in ()).throw(error))

        self.assertEqual(code, 2)
        self.assertEqual(out, "")
        self.assertIn("SESSION EXPIRED", err)
        self.assertNotIn("SECRETVALUE", err)


if __name__ == "__main__":
    unittest.main()
