# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for codex_meter.py.

The parsing runs on testdata/codex_wham_usage.json, a response recorded from
GET https://chatgpt.com/backend-api/wham/usage on 2026-10-24 with the user id,
account id, email and credit balance replaced; it holds no token. The
credential is read from a SQLite file built here with the schema of OpenCode's
`credential` table. No test touches the network or the real OpenCode database:
the HTTP call is an injected `urlopen`.
"""

import copy
import datetime
import http.client
import io
import json
import os
import sqlite3
import tempfile
import unittest
import unittest.mock
import urllib.error
import urllib.request

import codex_meter

TESTDATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "testdata")
UTC = datetime.timezone.utc
TOKEN = "tok-SECRET-0123456789"
ACCOUNT = "acct-SECRETACCOUNT"
URL = "https://chatgpt.com/backend-api/wham/usage"
# The credential expires four thousand seconds after NOW.
NOW = 1792869000.0
EXPIRES_MS = 1792873000000

SCHEMA = """CREATE TABLE `credential` (
  `id` text PRIMARY KEY, `integration_id` text, `label` text NOT NULL,
  `value` text NOT NULL, `connector_id` text, `method_id` text,
  `active` integer, `time_created` integer NOT NULL,
  `time_updated` integer NOT NULL)"""


def recorded():
    with open(os.path.join(TESTDATA, "codex_wham_usage.json"),
              encoding="utf-8") as f:
        return json.load(f)


def at(seconds):
    return datetime.datetime.fromtimestamp(seconds, UTC)


class FakeResponse(io.BytesIO):

    def __init__(self, body, status=200):
        super().__init__(body if isinstance(body, bytes) else body.encode())
        self.status = status

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()


class FakeUrlopen:
    """Records the request and answers with `body`, or raises `error`."""

    def __init__(self, body=None, error=None):
        self.body = json.dumps(recorded()) if body is None else body
        self.error = error
        self.requests = []
        self.timeouts = []

    def __call__(self, request, timeout=None):
        self.requests.append(request)
        self.timeouts.append(timeout)
        if self.error is not None:
            raise self.error
        return FakeResponse(self.body)


class FakeSocket:
    """What an HTTPConnection reads and writes in place of a network socket."""

    def __init__(self, raw):
        self.raw = raw
        self.sent = b""

    def sendall(self, data):
        self.sent += data

    def makefile(self, *args, **kwargs):
        return io.BytesIO(self.raw)

    def close(self):
        pass


class FakeHTTPSHandler(urllib.request.HTTPSHandler):
    """urllib's real request building and redirect handling over a fake
    socket: `raw` is the whole HTTP response each connection reads. `hosts`
    lists the host of each connection made."""

    def __init__(self, raw=None):
        super().__init__()
        self.raw = raw or (
            b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
            b"Connection: close\r\n\r\n" + json.dumps(recorded()).encode())
        self.hosts = []

    def https_open(self, request):
        handler = self

        class Connection(http.client.HTTPConnection):

            def connect(self):
                handler.hosts.append(self.host)
                self.sock = FakeSocket(handler.raw)

        return self.do_open(Connection, request)


class CredentialDb(unittest.TestCase):
    """A temporary OpenCode database to read the credential from."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.db = os.path.join(tmp.name, "opencode.db")
        self.rows = 0
        con = sqlite3.connect(self.db)
        con.execute(SCHEMA)
        con.commit()
        con.close()

    def clear(self):
        con = sqlite3.connect(self.db)
        con.execute("DELETE FROM credential")
        con.commit()
        con.close()

    def add(self, integration, value, active=1, created=1, label="x"):
        self.rows += 1
        con = sqlite3.connect(self.db)
        con.execute(
            "INSERT INTO credential VALUES (?, ?, ?, ?, NULL, NULL, ?, ?, ?)",
            ("cred_%d" % self.rows, integration, label, json.dumps(value),
             active, created, created))
        con.commit()
        con.close()

    def add_chatgpt(self, token=TOKEN, account=ACCOUNT,
                    method="chatgpt-headless", expires=EXPIRES_MS, **kwargs):
        value = {"type": "oauth", "methodID": method, "access": token,
                 "refresh": "refresh-SECRET", "expires": expires,
                 "metadata": {}}
        if account is not None:
            value["metadata"]["accountID"] = account
        self.add("openai", value, **kwargs)


class ReadCredentialTest(CredentialDb):

    def test_a_headless_credential_gives_token_account_and_expiry(self):
        self.add("anthropic", {"type": "key", "key": "sk-other"})
        self.add_chatgpt()
        cred = codex_meter.read_credential(self.db)
        self.assertEqual((cred.token, cred.account_id, cred.expires_ms),
                         (TOKEN, ACCOUNT, EXPIRES_MS))

    def test_a_browser_credential_is_read_the_same_way(self):
        self.add_chatgpt(method="chatgpt-browser")
        self.assertEqual(codex_meter.read_credential(self.db).token, TOKEN)

    def test_the_active_newest_credential_wins(self):
        self.add_chatgpt(token="inactive", active=0, created=9)
        self.add_chatgpt(token="old", created=1)
        self.add_chatgpt(token=TOKEN, created=2)
        self.assertEqual(codex_meter.read_credential(self.db).token, TOKEN)

    def test_an_inactive_credential_is_not_used(self):
        self.add_chatgpt(active=0)
        with self.assertRaisesRegex(codex_meter.CodexMeterError,
                                    "no active 'openai' credential"):
            codex_meter.read_credential(self.db)

    def test_a_token_sharing_credential_is_refused_naming_its_method(self):
        # The one russ had before 2026-10-24: its token is refused by
        # /wham/usage (HTTP 401) and it holds no account id.
        self.add_chatgpt(method="chatgpt-token-sharing", account=None)
        with self.assertRaises(codex_meter.CodexMeterError) as raised:
            codex_meter.read_credential(self.db)
        self.assertIn("chatgpt-token-sharing", str(raised.exception))
        self.assertIn("chatgpt-headless", str(raised.exception))
        self.assertNotIn(TOKEN, str(raised.exception))

    def test_a_credential_without_an_account_id_is_an_error(self):
        self.add_chatgpt(account=None)
        with self.assertRaisesRegex(codex_meter.CodexMeterError,
                                    "metadata.accountID"):
            codex_meter.read_credential(self.db)

    def test_a_credential_without_an_expiry_has_none(self):
        self.add("openai", {"type": "oauth", "methodID": "chatgpt-headless",
                            "access": TOKEN,
                            "metadata": {"accountID": ACCOUNT}})
        self.assertIsNone(codex_meter.read_credential(self.db).expires_ms)

    def test_the_token_and_account_are_not_in_the_credentials_repr(self):
        self.add_chatgpt()
        cred = codex_meter.read_credential(self.db)
        for text in (repr(cred), str(cred)):
            self.assertNotIn(TOKEN, text)
            self.assertNotIn(ACCOUNT, text)

    def test_no_openai_credential_is_an_error(self):
        self.add("anthropic", {"type": "key", "key": "sk-other"})
        with self.assertRaisesRegex(codex_meter.CodexMeterError, "no active"):
            codex_meter.read_credential(self.db)

    def test_a_missing_database_is_an_error_and_is_not_created(self):
        path = self.db + ".missing"
        with self.assertRaisesRegex(codex_meter.CodexMeterError, "opencode.db"):
            codex_meter.read_credential(path)
        self.assertFalse(os.path.exists(path))

    def test_a_database_without_the_table_is_an_error(self):
        os.unlink(self.db)
        sqlite3.connect(self.db).close()
        with self.assertRaises(codex_meter.CodexMeterError):
            codex_meter.read_credential(self.db)

    def test_the_database_is_opened_read_only(self):
        self.add_chatgpt()
        before = os.stat(self.db)
        codex_meter.read_credential(self.db)
        after = os.stat(self.db)
        self.assertEqual((before.st_mtime_ns, before.st_size),
                         (after.st_mtime_ns, after.st_size))
        self.assertEqual(
            sorted(os.listdir(os.path.dirname(self.db))), ["opencode.db"])

    def test_a_value_of_another_shape_is_an_error_not_naming_it(self):
        good = {"methodID": "chatgpt-headless", "metadata": {
            "accountID": ACCOUNT}}
        for value in ({"type": "oauth", "methodID": "chatgpt-headless"},
                      {"type": "key", "key": TOKEN},
                      {"type": "oauth", "access": 7, **good},
                      {"type": "oauth", "access": "", **good},
                      {"type": "oauth", "access": TOKEN, "methodID": 3,
                       "metadata": {"accountID": ACCOUNT}},
                      {"type": "oauth", "access": TOKEN, **good,
                       "expires": "soon"},
                      {"type": "oauth", "access": TOKEN, **good,
                       "expires": True},
                      {"type": "oauth", "access": TOKEN, "methodID":
                       "chatgpt-headless", "metadata": [ACCOUNT]},
                      ["a list", TOKEN]):
            with self.subTest(value=value):
                self.clear()
                self.add("openai", value)
                with self.assertRaises(codex_meter.CodexMeterError) as raised:
                    codex_meter.read_credential(self.db)
                self.assertNotIn(TOKEN, str(raised.exception))
                self.assertNotIn(ACCOUNT, str(raised.exception))

    def test_a_value_that_is_not_json_is_an_error_not_naming_it(self):
        con = sqlite3.connect(self.db)
        con.execute(
            "INSERT INTO credential VALUES ('c', 'openai', 'x', ?, NULL, "
            "NULL, 1, 1, 1)", ("not json " + TOKEN,))
        con.commit()
        con.close()
        with self.assertRaises(codex_meter.CodexMeterError) as raised:
            codex_meter.read_credential(self.db)
        self.assertNotIn(TOKEN, str(raised.exception))


class ReadCredentialValidationTest(CredentialDb):
    """http.client refuses a header value with a newline or a control
    character (ValueError) or non-latin-1 text (UnicodeEncodeError), and
    quotes the value in the message: the credential is checked first."""

    def test_a_token_that_is_not_printable_ascii_is_refused_unnamed(self):
        for bad in ("tok\nX-Injected: 1", "tok\r", "tok\x00", "to k",
                    "toké", "tok€", "\t"):
            with self.subTest(token=bad):
                self.clear()
                self.add_chatgpt(token=bad)
                with self.assertRaises(codex_meter.CodexMeterError) as raised:
                    codex_meter.read_credential(self.db)
                self.assertNotIn(bad, str(raised.exception))
                self.assertNotIn("X-Injected", str(raised.exception))

    def test_an_account_id_that_is_not_printable_ascii_is_refused_unnamed(
            self):
        for bad in ("acct_X\nX-Injected: 1", "acct\x7f", "acct é"):
            with self.subTest(account=bad):
                self.clear()
                self.add_chatgpt(account=bad)
                with self.assertRaises(codex_meter.CodexMeterError) as raised:
                    codex_meter.read_credential(self.db)
                self.assertNotIn("acct_X", str(raised.exception))
                self.assertNotIn(TOKEN, str(raised.exception))

    def test_a_bad_credential_fails_through_real_request_building(self):
        # No FakeUrlopen: the request goes through urllib and http.client.
        opener = urllib.request.build_opener(FakeHTTPSHandler())
        for token, account in (("tok-SECRET\nX: 1", ACCOUNT),
                               (TOKEN, "acct_SECRET\nX: 1"),
                               ("tok-SECRET-€", ACCOUNT)):
            with self.subTest(token=token, account=account):
                self.clear()
                self.add_chatgpt(token=token, account=account)
                with self.assertRaises(codex_meter.CodexMeterError) as raised:
                    codex_meter.read_status(
                        self.db, urlopen=opener.open, now=NOW)
                for secret in ("SECRET", token, account):
                    self.assertNotIn(secret, str(raised.exception))

    def test_fetch_status_turns_a_refused_header_into_a_meter_error(self):
        # Whatever reaches fetch_status, a value http.client refuses is not
        # a crash and is not quoted.
        opener = urllib.request.build_opener(FakeHTTPSHandler())
        for credential in (
                codex_meter.Credential("tok-SECRET\nX: 1", ACCOUNT, None),
                codex_meter.Credential(TOKEN, "acct_SECRET\nX: 1", None),
                codex_meter.Credential("tok-SECRET-€", ACCOUNT, None)):
            with self.subTest(credential=credential):
                with self.assertRaises(codex_meter.CodexMeterError) as raised:
                    codex_meter.fetch_status(credential, opener.open, NOW)
                self.assertNotIn("SECRET", str(raised.exception))
                self.assertIsNone(raised.exception.__cause__)
                self.assertTrue(raised.exception.__suppress_context__)


class ReadCredentialLockTest(CredentialDb):

    def test_a_locked_database_is_an_error_at_once_not_a_wait(self):
        # sqlite3.connect's default timeout (5 s) installs a sleeping busy
        # handler, a hidden timer (docs/style.md 1.11, 1.12): the connection
        # must be made with timeout=0.
        timeouts = []
        real = sqlite3.connect

        def connect(*args, **kwargs):
            timeouts.append(kwargs.get("timeout"))
            return real(*args, **kwargs)

        self.add_chatgpt()
        holder = real(self.db, isolation_level=None)
        self.addCleanup(holder.close)
        holder.execute("BEGIN EXCLUSIVE")
        with unittest.mock.patch.object(sqlite3, "connect", connect):
            with self.assertRaisesRegex(codex_meter.CodexMeterError, "locked"):
                codex_meter.read_credential(self.db)
        self.assertEqual(timeouts, [0])


class ParseStatusTest(unittest.TestCase):

    def parse(self, status):
        return codex_meter.parse_status(json.dumps(status))

    def test_the_recorded_response_gives_the_plan_and_both_windows(self):
        got = self.parse(recorded())
        self.assertEqual(
            (got.plan_type, got.allowed, got.limit_reached),
            ("plus", True, False))
        self.assertEqual(list(got.windows), ["primary", "secondary"])
        five = got.windows["primary"]
        self.assertEqual((five.used_percent, five.window_seconds, five.resets),
                         (6, 18000, at(1792884264)))
        self.assertEqual(five.label, "five-hour")
        week = got.windows["secondary"]
        self.assertEqual((week.used_percent, week.window_seconds, week.resets),
                         (1, 604800, at(1793471064)))
        self.assertEqual(week.label, "week")

    def test_a_window_of_another_length_is_labelled_by_its_seconds(self):
        status = recorded()
        status["rate_limit"]["primary_window"]["limit_window_seconds"] = 3600
        self.assertEqual(self.parse(status).windows["primary"].label,
                         "3600-second")

    def test_a_window_is_used_up_at_100_percent(self):
        status = recorded()
        status["rate_limit"]["primary_window"]["used_percent"] = 99
        self.assertFalse(self.parse(status).windows["primary"].used_up)
        status["rate_limit"]["primary_window"]["used_percent"] = 100
        self.assertTrue(self.parse(status).windows["primary"].used_up)

    def test_a_reached_limit_is_reported(self):
        status = recorded()
        status["rate_limit"].update(allowed=False, limit_reached=True)
        got = self.parse(status)
        self.assertEqual((got.allowed, got.limit_reached), (False, True))

    def test_fields_the_reader_does_not_use_may_be_added(self):
        status = recorded()
        status["somethingNew"] = {"a": 1}
        status["rate_limit"]["primary_window"]["alsoNew"] = "x"
        self.parse(status)

    def assertShapeError(self, status, pattern):
        with self.assertRaisesRegex(codex_meter.CodexMeterError, pattern):
            codex_meter.parse_status(
                status if isinstance(status, str) else json.dumps(status))

    def mutated(self, change):
        status = copy.deepcopy(recorded())
        change(status)
        return status

    def test_a_changed_shape_is_a_loud_error_naming_the_field(self):
        limit = lambda s: s["rate_limit"]
        cases = {
            "plan_type": lambda s: s.pop("plan_type"),
            "rate_limit": lambda s: s.pop("rate_limit"),
            "rate_limit.allowed": lambda s: limit(s).update(allowed="yes"),
            "rate_limit.limit_reached": lambda s: limit(s).pop(
                "limit_reached"),
            "primary_window": lambda s: limit(s).pop("primary_window"),
            "secondary_window": lambda s: limit(s).update(
                secondary_window=None),
            "primary_window.used_percent": lambda s: limit(s)[
                "primary_window"].update(used_percent="6"),
            "secondary_window.used_percent": lambda s: limit(s)[
                "secondary_window"].update(used_percent=True),
            "primary_window.used_percent negative": lambda s: limit(s)[
                "primary_window"].update(used_percent=-1),
            "primary_window.limit_window_seconds": lambda s: limit(s)[
                "primary_window"].pop("limit_window_seconds"),
            "secondary_window.limit_window_seconds zero": lambda s: limit(s)[
                "secondary_window"].update(limit_window_seconds=0),
            "primary_window.reset_at": lambda s: limit(s)[
                "primary_window"].update(reset_at="soon"),
            "secondary_window.reset_at": lambda s: limit(s)[
                "secondary_window"].pop("reset_at"),
        }
        for field, change in cases.items():
            with self.subTest(field=field):
                self.assertShapeError(
                    self.mutated(change), field.split(" ")[0])

    def test_a_missing_rate_limit_says_there_is_no_plan_window(self):
        status = recorded()
        status["rate_limit"] = None
        self.assertShapeError(status, "rate_limit is missing or not an object")

    def test_a_body_that_is_not_a_json_object_is_an_error(self):
        self.assertShapeError("<html>login</html>", "not JSON")
        self.assertShapeError("[1, 2]", "not a JSON object")
        self.assertShapeError("null", "not a JSON object")
        self.assertShapeError("", "not JSON")


class ReadStatusTest(CredentialDb):

    def read(self, urlopen, now=NOW):
        return codex_meter.read_status(self.db, urlopen=urlopen, now=now)

    def test_it_gets_the_usage_with_the_bearer_token_and_the_account(self):
        self.add_chatgpt()
        urlopen = FakeUrlopen()
        got = self.read(urlopen)
        self.assertEqual(len(urlopen.requests), 1)
        request = urlopen.requests[0]
        self.assertEqual((request.full_url, request.get_method()), (URL, "GET"))
        self.assertIsNone(request.data)
        headers = {k.lower(): v for k, v in request.header_items()}
        self.assertEqual(headers["authorization"], "Bearer " + TOKEN)
        self.assertEqual(headers["chatgpt-account-id"], ACCOUNT)
        self.assertEqual(headers["accept"], "application/json")
        self.assertEqual(got.windows["secondary"].window_seconds, 604800)

    def test_the_request_names_the_codex_client(self):
        # The agent Codex sends when it has no other
        # (codex-rs/backend-client/src/client.rs, `headers`).
        self.add_chatgpt()
        urlopen = FakeUrlopen()
        self.read(urlopen)
        headers = {k.lower(): v for k, v in urlopen.requests[0].header_items()}
        self.assertEqual(headers["user-agent"], "codex-cli")

    def test_the_request_has_a_deadline(self):
        # A request cannot say it is stuck (docs/style.md 1.11).
        self.add_chatgpt()
        urlopen = FakeUrlopen()
        self.read(urlopen)
        self.assertEqual(urlopen.timeouts, [codex_meter.TIMEOUT_S])

    def test_an_expired_token_is_an_error_and_no_request_is_made(self):
        self.add_chatgpt()
        urlopen = FakeUrlopen()
        with self.assertRaises(codex_meter.CodexMeterError) as raised:
            self.read(urlopen, now=EXPIRES_MS / 1000)
        self.assertEqual(urlopen.requests, [])
        self.assertIn("expired", str(raised.exception))
        self.assertIn("2026-10-24T20:16:40Z", str(raised.exception))
        self.assertIn("does not refresh", str(raised.exception))
        self.assertNotIn(TOKEN, str(raised.exception))

    def test_a_token_one_second_from_expiry_is_still_used(self):
        self.add_chatgpt()
        urlopen = FakeUrlopen()
        self.read(urlopen, now=EXPIRES_MS / 1000 - 1)
        self.assertEqual(len(urlopen.requests), 1)

    def test_a_refused_token_is_an_error_with_the_status_and_no_secret(self):
        self.add_chatgpt()
        error = urllib.error.HTTPError(
            URL, 401, "Unauthorized", {}, io.BytesIO(TOKEN.encode()))
        with self.assertRaises(codex_meter.CodexMeterError) as raised:
            self.read(FakeUrlopen(error=error))
        self.assertIn("HTTP 401", str(raised.exception))
        self.assertIn("refused the token", str(raised.exception))
        self.assertNotIn(TOKEN, str(raised.exception))
        self.assertNotIn(ACCOUNT, str(raised.exception))

    def test_another_status_is_an_error_naming_it(self):
        self.add_chatgpt()
        error = urllib.error.HTTPError(URL, 503, "x", {}, io.BytesIO(b""))
        with self.assertRaisesRegex(codex_meter.CodexMeterError, "HTTP 503"):
            self.read(FakeUrlopen(error=error))

    def test_a_redirect_is_refused_and_not_followed_with_the_credential(self):
        # urllib's default handler would send Authorization and
        # ChatGPT-Account-Id to the Location, even over http.
        self.add_chatgpt()
        for location in ("https://other.example/usage",
                         "http://other.example/usage"):
            with self.subTest(location=location):
                handler = FakeHTTPSHandler(
                    ("HTTP/1.1 302 Found\r\nLocation: %s\r\n"
                     "Content-Length: 0\r\nConnection: close\r\n\r\n"
                     % location).encode())
                opener = codex_meter.make_opener(handler)
                with self.assertRaisesRegex(codex_meter.CodexMeterError,
                                            "HTTP 302") as raised:
                    self.read(opener.open)
                self.assertEqual(handler.hosts, ["chatgpt.com"])
                self.assertNotIn(TOKEN, str(raised.exception))

    def test_an_unreachable_service_is_an_error(self):
        self.add_chatgpt()
        error = urllib.error.URLError("name resolution failed")
        with self.assertRaisesRegex(codex_meter.CodexMeterError,
                                    "name resolution failed"):
            self.read(FakeUrlopen(error=error))

    def test_a_timeout_is_an_error(self):
        self.add_chatgpt()
        with self.assertRaisesRegex(codex_meter.CodexMeterError, "timed out"):
            self.read(FakeUrlopen(error=TimeoutError("timed out")))

    def test_a_changed_response_is_an_error(self):
        self.add_chatgpt()
        with self.assertRaisesRegex(codex_meter.CodexMeterError, "plan_type"):
            self.read(FakeUrlopen(body=json.dumps({"product": "go"})))

    def test_no_error_names_the_token_or_the_account(self):
        self.add_chatgpt()
        for body in ("null", "[]", "nope", json.dumps({"rate_limit": {}})):
            with self.subTest(body=body):
                with self.assertRaises(codex_meter.CodexMeterError) as raised:
                    self.read(FakeUrlopen(body=body))
                self.assertNotIn(TOKEN, str(raised.exception))
                self.assertNotIn(ACCOUNT, str(raised.exception))

    def test_the_default_database_is_under_the_home_directory(self):
        self.assertEqual(
            codex_meter.db_path("/home/someone"),
            "/home/someone/.local/share/opencode/opencode.db")


def usage_body(five, week):
    """The recorded response with the windows used this many percent."""
    body = recorded()
    body["rate_limit"]["primary_window"]["used_percent"] = five
    body["rate_limit"]["secondary_window"]["used_percent"] = week
    return json.dumps(body)


class LimitResetTest(unittest.TestCase):
    """The reset a refusal "usage limit has been reached" waits for."""

    def reset(self, five, week):
        status = codex_meter.parse_status(usage_body(five, week))
        return codex_meter.limit_reset(status)

    def test_a_used_up_five_hour_window_gives_its_reset(self):
        self.assertEqual(self.reset(100, 50), at(1792884264))

    def test_a_used_up_week_gives_its_reset(self):
        self.assertEqual(self.reset(10, 100), at(1793471064))

    def test_both_used_up_gives_the_later_reset(self):
        self.assertEqual(self.reset(100, 100), at(1793471064))

    def test_no_window_used_up_gives_none(self):
        self.assertIsNone(self.reset(99.9, 99.9))


class MainTest(CredentialDb):
    """The command line prints the windows, for a manual check."""

    def run_main(self, *args, urlopen=None, environ=None):
        out, err = io.StringIO(), io.StringIO()
        code = codex_meter.main(
            list(args), stdout=out, stderr=err,
            urlopen=urlopen or FakeUrlopen(), environ=environ or {}, now=NOW)
        return code, out.getvalue(), err.getvalue()

    def test_it_prints_the_plan_and_each_window_with_its_use_and_reset(self):
        self.add_chatgpt()
        code, out, err = self.run_main("--db", self.db)
        self.assertEqual((code, err), (0, ""))
        self.assertEqual(out.splitlines(), [
            "plan plus: allowed, limit not reached",
            "five-hour   6.0% used  resets 2026-10-24T23:24:24Z",
            "week        1.0% used  resets 2026-10-31T18:24:24Z",
        ])

    def test_a_reached_limit_is_printed(self):
        self.add_chatgpt()
        status = recorded()
        status["rate_limit"].update(allowed=False, limit_reached=True)
        code, out, _ = self.run_main(
            "--db", self.db, urlopen=FakeUrlopen(json.dumps(status)))
        self.assertEqual(code, 0)
        self.assertEqual(out.splitlines()[0],
                         "plan plus: not allowed, limit reached")

    def test_json_prints_the_same_figures_as_one_object(self):
        self.add_chatgpt()
        code, out, err = self.run_main("--db", self.db, "--json")
        self.assertEqual((code, err), (0, ""))
        self.assertEqual(json.loads(out), {
            "plan_type": "plus",
            "allowed": True,
            "limit_reached": False,
            "windows": {
                "primary": {
                    "label": "five-hour",
                    "used_percent": 6,
                    "window_seconds": 18000,
                    "resets_at": "2026-10-24T23:24:24Z",
                },
                "secondary": {
                    "label": "week",
                    "used_percent": 1,
                    "window_seconds": 604800,
                    "resets_at": "2026-10-31T18:24:24Z",
                },
            },
        })

    def test_reset_prints_only_the_reset_of_the_window_that_is_used_up(self):
        self.add_chatgpt()
        for five, week, want in ((100, 1, "2026-10-24T23:24:24Z"),
                                 (6, 100, "2026-10-31T18:24:24Z"),
                                 (100, 100, "2026-10-31T18:24:24Z")):
            with self.subTest(five=five, week=week):
                code, out, err = self.run_main(
                    "--db", self.db, "--reset",
                    urlopen=FakeUrlopen(usage_body(five, week)))
                self.assertEqual((code, out, err), (0, want + "\n", ""))

    def test_reset_with_no_window_used_up_says_so_and_exits_1(self):
        self.add_chatgpt()
        code, out, err = self.run_main("--db", self.db, "--reset")
        self.assertEqual((code, out), (1, ""))
        self.assertEqual(err, "codex_meter: no window is used up\n")

    def test_reset_with_an_unreadable_meter_exits_1_naming_the_cause(self):
        self.add_chatgpt()
        error = urllib.error.HTTPError(URL, 503, "x", {}, io.BytesIO(b""))
        code, out, err = self.run_main(
            "--db", self.db, "--reset", urlopen=FakeUrlopen(error=error))
        self.assertEqual((code, out), (1, ""))
        self.assertEqual(err, "codex_meter: wham usage: HTTP 503\n")
        self.assertNotIn(TOKEN, err)

    def test_it_never_prints_the_token_or_the_account(self):
        self.add_chatgpt()
        for args in (("--db", self.db), ("--db", self.db, "--json")):
            code, out, err = self.run_main(*args)
            for text in (out, err):
                self.assertNotIn(TOKEN, text)
                self.assertNotIn(ACCOUNT, text)

    def test_a_failure_is_one_line_on_stderr_and_exit_1(self):
        self.add_chatgpt()
        error = urllib.error.HTTPError(URL, 503, "x", {}, io.BytesIO(b""))
        for args in (("--db", self.db), ("--db", self.db, "--json")):
            code, out, err = self.run_main(
                *args, urlopen=FakeUrlopen(error=error))
            self.assertEqual((code, out), (1, ""))
            self.assertEqual(err, "codex_meter: wham usage: HTTP 503\n")

    def test_the_database_defaults_to_the_one_under_home(self):
        code, _, err = self.run_main(environ={"HOME": os.path.dirname(self.db)})
        self.assertEqual(code, 1)
        self.assertIn(".local/share/opencode/opencode.db", err)

    def test_an_unknown_flag_is_a_usage_error(self):
        with unittest.mock.patch("sys.stderr", io.StringIO()):
            code, out, _ = self.run_main("--nope")
        self.assertEqual((code, out), (2, ""))


if __name__ == "__main__":
    unittest.main()
