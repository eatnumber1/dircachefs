# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for opencode_go.py.

The parsing runs on testdata/opencode_go_status.json, a response recorded from
GET https://opencode.ai/console/api/go/status on 2026-10-24 with the user and
payment ids replaced; it holds no token and no org id. The credential is read
from a SQLite file built here with the schema of OpenCode's `credential` table.
No test touches the network or the real OpenCode database: the HTTP call is an
injected `urlopen`.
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

import opencode_go

TESTDATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "testdata")
UTC = datetime.timezone.utc
TOKEN = "tok-SECRET-0123456789"
ORG = "org_TESTORG"
URL = "https://opencode.ai/console/api/go/status"

SCHEMA = """CREATE TABLE `credential` (
  `id` text PRIMARY KEY, `integration_id` text, `label` text NOT NULL,
  `value` text NOT NULL, `connector_id` text, `method_id` text,
  `active` integer, `time_created` integer NOT NULL,
  `time_updated` integer NOT NULL)"""


def recorded():
    with open(os.path.join(TESTDATA, "opencode_go_status.json"),
              encoding="utf-8") as f:
        return json.load(f)


def at(text):
    return datetime.datetime.fromisoformat(text.replace("Z", "+00:00"))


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

    def add(self, integration, value, active=1, created=1, label="x"):
        self.rows += 1
        con = sqlite3.connect(self.db)
        con.execute(
            "INSERT INTO credential VALUES (?, ?, ?, ?, NULL, NULL, ?, ?, ?)",
            ("cred_%d" % self.rows, integration, label, json.dumps(value),
             active, created, created))
        con.commit()
        con.close()

    def add_oauth(self, token=TOKEN, org=ORG, **kwargs):
        meta = {"server": "https://opencode.ai/console"}
        if org is not None:
            meta["orgID"] = org
        self.add("opencode", {"type": "oauth", "access": token,
                              "refresh": "refresh-SECRET", "metadata": meta},
                 **kwargs)


class ReadCredentialTest(CredentialDb):

    def test_an_oauth_credential_gives_the_access_token_and_the_org(self):
        self.add("anthropic", {"type": "key", "key": "sk-other"})
        self.add_oauth()
        cred = opencode_go.read_credential(self.db)
        self.assertEqual((cred.token, cred.org_id), (TOKEN, ORG))

    def test_a_key_credential_gives_the_key(self):
        self.add("opencode", {"type": "key", "key": TOKEN,
                              "metadata": {"orgID": ORG}})
        cred = opencode_go.read_credential(self.db)
        self.assertEqual((cred.token, cred.org_id), (TOKEN, ORG))

    def test_a_credential_without_an_org_has_none(self):
        self.add_oauth(org=None)
        self.assertIsNone(opencode_go.read_credential(self.db).org_id)

    def test_the_active_newest_credential_wins(self):
        self.add_oauth(token="inactive", active=0, created=9)
        self.add_oauth(token="old", created=1)
        self.add_oauth(token=TOKEN, created=2)
        self.assertEqual(opencode_go.read_credential(self.db).token, TOKEN)

    def test_the_token_is_not_in_the_credentials_repr(self):
        self.add_oauth()
        cred = opencode_go.read_credential(self.db)
        self.assertNotIn(TOKEN, repr(cred))
        self.assertNotIn(TOKEN, str(cred))

    def test_no_opencode_credential_is_an_error(self):
        self.add("anthropic", {"type": "key", "key": "sk-other"})
        with self.assertRaisesRegex(opencode_go.GoMeterError, "no.*opencode"):
            opencode_go.read_credential(self.db)

    def test_a_missing_database_is_an_error_and_is_not_created(self):
        path = self.db + ".missing"
        with self.assertRaisesRegex(opencode_go.GoMeterError, "opencode.db"):
            opencode_go.read_credential(path)
        self.assertFalse(os.path.exists(path))

    def test_a_database_without_the_table_is_an_error(self):
        os.unlink(self.db)
        sqlite3.connect(self.db).close()
        with self.assertRaises(opencode_go.GoMeterError):
            opencode_go.read_credential(self.db)

    def test_the_database_is_opened_read_only(self):
        self.add_oauth()
        before = os.stat(self.db)
        opencode_go.read_credential(self.db)
        after = os.stat(self.db)
        self.assertEqual((before.st_mtime_ns, before.st_size),
                         (after.st_mtime_ns, after.st_size))
        self.assertEqual(
            sorted(os.listdir(os.path.dirname(self.db))), ["opencode.db"])

    def test_a_value_of_another_shape_is_an_error_not_naming_it(self):
        for value in ({"type": "oauth"}, {"type": "wat", "x": TOKEN},
                      {"type": "key", "key": 7}, ["a list", TOKEN]):
            with self.subTest(value=value):
                con = sqlite3.connect(self.db)
                con.execute("DELETE FROM credential")
                con.commit()
                con.close()
                self.add("opencode", value)
                with self.assertRaises(opencode_go.GoMeterError) as raised:
                    opencode_go.read_credential(self.db)
                self.assertNotIn(TOKEN, str(raised.exception))

    def test_a_value_that_is_not_json_is_an_error_not_naming_it(self):
        con = sqlite3.connect(self.db)
        con.execute(
            "INSERT INTO credential VALUES ('c', 'opencode', 'x', ?, NULL, "
            "NULL, 1, 1, 1)", ("not json " + TOKEN,))
        con.commit()
        con.close()
        with self.assertRaises(opencode_go.GoMeterError) as raised:
            opencode_go.read_credential(self.db)
        self.assertNotIn(TOKEN, str(raised.exception))


class ReadCredentialValidationTest(CredentialDb):
    """http.client refuses a header value with a newline or a control
    character (ValueError) or non-latin-1 text (UnicodeEncodeError), and
    quotes the value in the message: the credential is checked first."""

    def test_a_token_that_is_not_printable_ascii_is_refused_unnamed(self):
        for bad in ("tok\nX-Injected: 1", "tok\r", "tok\x00", "to k",
                    "tok\u00e9", "tok\u20ac", "\t"):
            with self.subTest(token=bad):
                con = sqlite3.connect(self.db)
                con.execute("DELETE FROM credential")
                con.commit()
                con.close()
                self.add_oauth(token=bad)
                with self.assertRaises(opencode_go.GoMeterError) as raised:
                    opencode_go.read_credential(self.db)
                self.assertNotIn(bad, str(raised.exception))
                self.assertNotIn("X-Injected", str(raised.exception))

    def test_an_org_id_that_is_not_printable_ascii_is_refused_unnamed(self):
        for bad in ("org_X\nX-Injected: 1", "org\x7f", "org \u00e9", ""):
            with self.subTest(org=bad):
                con = sqlite3.connect(self.db)
                con.execute("DELETE FROM credential")
                con.commit()
                con.close()
                self.add_oauth(org=bad)
                with self.assertRaises(opencode_go.GoMeterError) as raised:
                    opencode_go.read_credential(self.db)
                self.assertNotIn("org_X", str(raised.exception))
                self.assertNotIn(TOKEN, str(raised.exception))

    def test_a_bad_credential_fails_through_real_request_building(self):
        # No FakeUrlopen: the request goes through urllib and http.client.
        opener = urllib.request.build_opener(FakeHTTPSHandler())
        for token, org in (("tok-SECRET\nX: 1", ORG),
                           (TOKEN, "org_SECRET\nX: 1"),
                           ("tok-SECRET-\u20ac", ORG)):
            with self.subTest(token=token, org=org):
                con = sqlite3.connect(self.db)
                con.execute("DELETE FROM credential")
                con.commit()
                con.close()
                self.add_oauth(token=token, org=org)
                with self.assertRaises(opencode_go.GoMeterError) as raised:
                    opencode_go.read_status(self.db, urlopen=opener.open)
                for secret in ("SECRET", "org_SECRET", token, org):
                    self.assertNotIn(secret, str(raised.exception))

    def test_fetch_status_turns_a_refused_header_into_a_meter_error(self):
        # Whatever reaches fetch_status, a value http.client refuses is not
        # a crash and is not quoted.
        opener = urllib.request.build_opener(FakeHTTPSHandler())
        for credential in (
                opencode_go.Credential("tok-SECRET\nX: 1", None),
                opencode_go.Credential(TOKEN, "org_SECRET\nX: 1"),
                opencode_go.Credential("tok-SECRET-\u20ac", None)):
            with self.subTest(credential=credential):
                with self.assertRaises(opencode_go.GoMeterError) as raised:
                    opencode_go.fetch_status(credential, opener.open)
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

        self.add_oauth()
        holder = real(self.db, isolation_level=None)
        self.addCleanup(holder.close)
        holder.execute("BEGIN EXCLUSIVE")
        with unittest.mock.patch.object(sqlite3, "connect", connect):
            with self.assertRaisesRegex(opencode_go.GoMeterError, "locked"):
                opencode_go.read_credential(self.db)
        self.assertEqual(timeouts, [0])


class ParseStatusTest(unittest.TestCase):

    def parse(self, status):
        return opencode_go.parse_status(json.dumps(status))

    def test_the_recorded_response_gives_the_three_windows(self):
        got = self.parse(recorded())
        self.assertEqual(list(got.windows), ["fiveHour", "week", "month"])
        five = got.windows["fiveHour"]
        self.assertEqual((five.used, five.limit),
                         (576343200, 4800000000))
        self.assertEqual(five.resets, at("2026-10-24T12:26:58Z"))
        self.assertEqual(five.starts, at("2026-10-24T07:26:58Z"))
        week = got.windows["week"]
        self.assertEqual((week.used, week.limit),
                         (576343200, 12000000000))
        self.assertEqual(week.resets, at("2026-10-26T00:00:00Z"))
        self.assertEqual(week.starts, at("2026-10-19T00:00:00Z"))
        month = got.windows["month"]
        self.assertEqual((month.used, month.limit),
                         (576343200, 24000000000))
        self.assertEqual(month.resets, at("2026-11-24T07:20:38Z"))
        # The month has no startsAt of its own: the billing period's is it.
        self.assertEqual(month.starts, at("2026-10-24T07:20:38Z"))

    def test_percent_is_exact_and_capped_at_100(self):
        got = self.parse(recorded())
        self.assertAlmostEqual(got.windows["fiveHour"].percent, 12.007, 3)
        status = recorded()
        status["access"]["meters"]["week"]["usedMicroCents"] = "13000000000"
        self.assertEqual(self.parse(status).windows["week"].percent, 100)

    def test_a_window_is_used_up_at_its_limit(self):
        status = recorded()
        meter = status["access"]["meters"]["week"]
        meter["usedMicroCents"] = str(int(meter["limitMicroCents"]) - 1)
        self.assertFalse(self.parse(status).windows["week"].used_up)
        meter["usedMicroCents"] = meter["limitMicroCents"]
        self.assertTrue(self.parse(status).windows["week"].used_up)

    def test_an_unstarted_five_hour_window_has_no_reset(self):
        status = recorded()
        meter = status["access"]["meters"]["fiveHour"]
        meter.update(startsAt=None, resetsAt=None, usedMicroCents="0")
        five = self.parse(status).windows["fiveHour"]
        self.assertEqual((five.used, five.starts, five.resets),
                         (0, None, None))

    def test_fields_the_reader_does_not_use_may_be_added(self):
        status = recorded()
        status["somethingNew"] = {"a": 1}
        status["access"]["meters"]["week"]["alsoNew"] = "x"
        self.parse(status)

    def assertShapeError(self, status, pattern):
        with self.assertRaisesRegex(opencode_go.GoMeterError, pattern):
            opencode_go.parse_status(
                status if isinstance(status, str) else json.dumps(status))

    def mutated(self, change):
        status = copy.deepcopy(recorded())
        change(status)
        return status

    def test_a_changed_shape_is_a_loud_error_naming_the_field(self):
        meters = lambda s: s["access"]["meters"]
        cases = {
            "access": lambda s: s.pop("access"),
            "meters": lambda s: s["access"].pop("meters"),
            "month": lambda s: meters(s).pop("month"),
            "fiveHour": lambda s: meters(s).update(fiveHour=[]),
            "usedMicroCents": lambda s: meters(s)["week"].pop(
                "usedMicroCents"),
            "limitMicroCents": lambda s: meters(s)["week"].update(
                limitMicroCents=12000000000),
            "week.usedMicroCents": lambda s: meters(s)["week"].update(
                usedMicroCents="12.5"),
            "week.limitMicroCents": lambda s: meters(s)["week"].update(
                limitMicroCents="0"),
            "week.resetsAt": lambda s: meters(s)["week"].update(
                resetsAt=None),
            "month.resetsAt": lambda s: meters(s)["month"].update(
                resetsAt="next tuesday"),
            "access.startsAt": lambda s: s["access"].pop("startsAt"),
        }
        for field, change in cases.items():
            with self.subTest(field=field):
                self.assertShapeError(self.mutated(change), field)

    def test_a_used_up_five_hour_window_must_say_when_it_resets(self):
        status = recorded()
        meter = status["access"]["meters"]["fiveHour"]
        meter.update(resetsAt=None, usedMicroCents=meter["limitMicroCents"])
        self.assertShapeError(status, "fiveHour.*resetsAt")

    def test_no_go_subscription_is_an_error(self):
        self.assertShapeError("null", "no Go subscription")
        status = recorded()
        status["access"] = None
        self.assertShapeError(status, "no Go subscription")

    def test_a_body_that_is_not_a_json_object_is_an_error(self):
        self.assertShapeError("<html>login</html>", "not JSON")
        self.assertShapeError("[1, 2]", "not a JSON object")
        self.assertShapeError("", "not JSON")


class ReadStatusTest(CredentialDb):

    def read(self, urlopen):
        return opencode_go.read_status(self.db, urlopen=urlopen)

    def test_it_gets_the_status_with_the_bearer_token_and_the_org(self):
        self.add_oauth()
        urlopen = FakeUrlopen()
        got = self.read(urlopen)
        self.assertEqual(len(urlopen.requests), 1)
        request = urlopen.requests[0]
        self.assertEqual((request.full_url, request.get_method()), (URL, "GET"))
        self.assertIsNone(request.data)
        headers = {k.lower(): v for k, v in request.header_items()}
        self.assertEqual(headers["authorization"], "Bearer " + TOKEN)
        self.assertEqual(headers["x-org-id"], ORG)
        self.assertEqual(headers["accept"], "application/json")
        self.assertEqual(got.windows["week"].limit, 12000000000)

    def test_the_request_names_this_client_not_the_default_urllib_agent(self):
        # Cloudflare answers the default `Python-urllib/3.x` agent with
        # "Error 1010: Access denied" (HTTP 403), seen live on 2026-10-24; a
        # fake urlopen cannot show that, so the request must carry its own.
        self.add_oauth()
        urlopen = FakeUrlopen()
        self.read(urlopen)
        headers = {k.lower(): v for k, v in urlopen.requests[0].header_items()}
        self.assertTrue(headers["user-agent"].startswith("dcfs-"), headers)

    def test_no_org_sends_no_org_header(self):
        self.add_oauth(org=None)
        urlopen = FakeUrlopen()
        self.read(urlopen)
        headers = {k.lower() for k, _ in urlopen.requests[0].header_items()}
        self.assertNotIn("x-org-id", headers)

    def test_the_request_has_a_deadline(self):
        # A request cannot say it is stuck (docs/style.md 1.11).
        self.add_oauth()
        urlopen = FakeUrlopen()
        self.read(urlopen)
        self.assertEqual(urlopen.timeouts, [opencode_go.TIMEOUT_S])

    def test_a_refused_request_is_an_error_with_the_status_and_no_token(self):
        self.add_oauth()
        error = urllib.error.HTTPError(
            URL, 401, "Unauthorized", {}, io.BytesIO(TOKEN.encode()))
        with self.assertRaises(opencode_go.GoMeterError) as raised:
            self.read(FakeUrlopen(error=error))
        self.assertIn("401", str(raised.exception))
        self.assertIn("OpenCode refreshes its token when it runs",
                      str(raised.exception))
        self.assertNotIn(TOKEN, str(raised.exception))
        self.assertNotIn(ORG, str(raised.exception))

    def test_a_redirect_is_refused_and_not_followed_with_the_credential(self):
        # urllib's default handler would send Authorization and x-org-id to
        # the Location, even over http.
        self.add_oauth()
        for location in ("https://other.example/status",
                         "http://other.example/status"):
            with self.subTest(location=location):
                handler = FakeHTTPSHandler(
                    ("HTTP/1.1 302 Found\r\nLocation: %s\r\n"
                     "Content-Length: 0\r\nConnection: close\r\n\r\n"
                     % location).encode())
                opener = opencode_go.make_opener(handler)
                with self.assertRaisesRegex(opencode_go.GoMeterError,
                                            "HTTP 302") as raised:
                    self.read(opener.open)
                self.assertEqual(handler.hosts, ["opencode.ai"])
                self.assertNotIn(TOKEN, str(raised.exception))

    def test_an_unreachable_service_is_an_error(self):
        self.add_oauth()
        error = urllib.error.URLError("name resolution failed")
        with self.assertRaisesRegex(opencode_go.GoMeterError,
                                    "name resolution failed"):
            self.read(FakeUrlopen(error=error))

    def test_a_timeout_is_an_error(self):
        self.add_oauth()
        with self.assertRaisesRegex(opencode_go.GoMeterError, "timed out"):
            self.read(FakeUrlopen(error=TimeoutError("timed out")))

    def test_a_changed_response_is_an_error(self):
        self.add_oauth()
        with self.assertRaisesRegex(opencode_go.GoMeterError, "access"):
            self.read(FakeUrlopen(body=json.dumps({"product": "go"})))

    def test_no_error_names_the_token_or_the_org(self):
        self.add_oauth()
        bodies = ["null", "[]", "nope", json.dumps({"access": {}})]
        for body in bodies:
            with self.subTest(body=body):
                with self.assertRaises(opencode_go.GoMeterError) as raised:
                    self.read(FakeUrlopen(body=body))
                self.assertNotIn(TOKEN, str(raised.exception))
                self.assertNotIn(ORG, str(raised.exception))

    def test_the_default_database_is_under_the_home_directory(self):
        self.assertEqual(
            opencode_go.db_path("/home/someone"),
            "/home/someone/.local/share/opencode/opencode.db")


class MainTest(CredentialDb):
    """The command line prints the windows, for a manual check."""

    def run_main(self, *args, urlopen=None, environ=None):
        out, err = io.StringIO(), io.StringIO()
        code = opencode_go.main(
            list(args), stdout=out, stderr=err,
            urlopen=urlopen or FakeUrlopen(), environ=environ or {})
        return code, out.getvalue(), err.getvalue()

    def test_it_prints_each_window_with_its_use_and_reset(self):
        self.add_oauth()
        code, out, err = self.run_main("--db", self.db)
        self.assertEqual((code, err), (0, ""))
        self.assertEqual(out.splitlines(), [
            "five-hour  12.0% used  resets 2026-10-24T12:26:58Z",
            "week        4.8% used  resets 2026-10-26T00:00:00Z",
            "month       2.4% used  resets 2026-11-24T07:20:38Z",
        ])

    def test_an_unstarted_window_says_so(self):
        self.add_oauth()
        status = recorded()
        status["access"]["meters"]["fiveHour"].update(
            startsAt=None, resetsAt=None, usedMicroCents="0")
        code, out, _ = self.run_main(
            "--db", self.db, urlopen=FakeUrlopen(json.dumps(status)))
        self.assertEqual(code, 0)
        self.assertIn("five-hour   0.0% used  not started", out)

    def test_it_never_prints_the_token_or_the_org(self):
        self.add_oauth()
        code, out, err = self.run_main("--db", self.db)
        for text in (out, err):
            self.assertNotIn(TOKEN, text)
            self.assertNotIn(ORG, text)

    def test_a_failure_is_one_line_on_stderr_and_exit_1(self):
        self.add_oauth()
        error = urllib.error.HTTPError(URL, 503, "x", {}, io.BytesIO(b""))
        code, out, err = self.run_main(
            "--db", self.db, urlopen=FakeUrlopen(error=error))
        self.assertEqual((code, out), (1, ""))
        self.assertEqual(err, "opencode_go: Go status: HTTP 503\n")

    def test_the_database_defaults_to_the_one_under_home(self):
        code, _, err = self.run_main(environ={"HOME": os.path.dirname(self.db)})
        self.assertEqual(code, 1)
        self.assertIn(".local/share/opencode/opencode.db", err)


if __name__ == "__main__":
    unittest.main()
