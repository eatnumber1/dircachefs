# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for api_route.py: foreman's api/MODEL route over api_proxy.py (plan
step F633). A fake upstream and a sentinel key stand in for the network and
the real key."""

import datetime
import http.client
import io
import json
import os
import stat
import subprocess
import tempfile
import threading
import unittest
from unittest import mock

import api_audit
import api_credit
import api_route
import console_balance
import gate_adversary
import hermetic_home

UTC = datetime.timezone.utc
NOW = datetime.datetime(2026, 11, 8, 12, 0, 0, tzinfo=UTC)
SENTINEL = "sk-ant-SENTINELKEY-0123456789"
SSE = (
    'event: message_start\n'
    'data: {"type":"message_start","message":{"model":"claude-opus-5-5",'
    '"usage":{"input_tokens":1000,"output_tokens":1}}}\n\n'
    'event: message_delta\n'
    'data: {"type":"message_delta","usage":{"output_tokens":500}}\n\n'
    'event: message_stop\n'
    'data: {"type":"message_stop"}\n\n')
# 1000 * 4 + 500 * 20 = 14000 per million tokens.
SSE_COST = 0.014
BODY = {"model": "claude-opus-5-5", "messages": [], "max_tokens": 100}
ORG = "00000000-0000-4000-8000-0000000000aa"
# The shape of the Console's prepaid/credits reply (console_balance.py),
# every id and amount made up: $100,000.00 purchased beside the promotion.
PURCHASED_CENTS = 10_000_000

setUpModule = hermetic_home.set_up_module
tearDownModule = hermetic_home.tear_down_module


class FakeReply:
    status = 200
    content_type = "text/event-stream"
    headers = {}

    def __init__(self):
        self.data = SSE.encode()

    def read1(self, size):
        chunk, self.data = self.data[:size], self.data[size:]
        return chunk

    def close(self):
        pass


def fake_upstream(method, path, headers, body):
    return FakeReply()


class ModelOfTest(unittest.TestCase):

    def test_the_prefix_names_the_route_and_the_rest_the_model(self):
        self.assertEqual(api_route.model_of("api/claude-opus-5-5"),
                         "claude-opus-5-5")
        self.assertEqual(api_route.model_of(" api/claude-opus-5-5 "),
                         "claude-opus-5-5")

    def test_an_effort_suffix_is_the_effort_not_part_of_the_model(self):
        # F1152: chain entries name the effort as max/MODEL#EFFORT does;
        # the forwarder prices MODEL, and the CLI takes the effort.
        self.assertEqual(api_route.model_of("api/claude-opus-5-5#medium"),
                         "claude-opus-5-5")
        self.assertEqual(api_route.effort_of("api/claude-opus-5-5#medium"),
                         "medium")
        self.assertIsNone(api_route.effort_of("api/claude-opus-5-5"))
        self.assertIsNone(api_route.effort_of("max/claude-opus-5-5#high"))

    def test_an_effort_with_no_model_is_not_the_route(self):
        # Callers test `is None`; an empty model is no model.
        self.assertIsNone(api_route.model_of("api/#medium"))
        self.assertIsNone(api_route.effort_of("api/#medium"))

    def test_any_other_name_is_not_the_route(self):
        for name in ("claude-opus-5-5", "opencode-go/x", "api/", "api",
                     "API/claude-opus-5-5", "", None):
            self.assertIsNone(api_route.model_of(name), name)


class RouteCase(unittest.TestCase):

    # The Console's reading set_credit records before each test, or None
    # for none.
    CREDIT_USD = 100.0

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.key = os.path.join(self.dir.name, "anthropic.key")
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")
        if self.CREDIT_USD is not None:
            self.set_credit(self.CREDIT_USD)
        with open(self.key, "w", encoding="utf-8") as f:
            f.write(SENTINEL + "\n")
        # The settle time is measured, for these tests (the gate has its
        # own in RefusalTest).
        patch = mock.patch.object(api_credit, "LAG_SETTLE_MEASURED",
                                  "2026-11-09")
        patch.start()
        self.addCleanup(patch.stop)

    def set_credit(self, usd):
        """The Console's reading: `usd` to spend above the margin kept
        back, as of the window's start."""
        start = datetime.datetime(2026, 11, 7, 1, 46, 14, tzinfo=UTC)
        api_credit.record_reading(
            self.ledger, start, datetime.datetime(2026, 12, 10, tzinfo=UTC),
            round(usd * 1e6) + api_credit.MARGIN_MICRO, start)

    def route(self, model="claude-opus-5-5", ceiling=None, run="run-1"):
        if ceiling is not None:
            self.set_credit(ceiling)
        return api_route.ApiRoute(
            model, run, os.path.join(self.dir.name, "proxy.log"),
            ledger=self.ledger, key_file=self.key,
            upstream=fake_upstream, now=lambda: NOW)

    def helper_output(self, route):
        """What the CLI gets from apiKeyHelper: the helper runs through a
        shell and prints the key."""
        helper = json.loads(route.settings())["apiKeyHelper"]
        return subprocess.run(helper, shell=True, capture_output=True,
                              text=True, check=True).stdout.strip()

    def post(self, route):
        env = route.env()
        port = int(env["ANTHROPIC_BASE_URL"].rsplit(":", 1)[1])
        conn = http.client.HTTPConnection("127.0.0.1", port)
        conn.request("POST", "/v1/messages", body=json.dumps(BODY),
                     headers={"content-type": "application/json",
                              "x-api-key": self.helper_output(route)})
        reply = conn.getresponse()
        self.reply_text = reply.read().decode()
        conn.close()
        return reply.status


class RefusalTest(RouteCase):

    def test_a_ready_route_is_not_refused(self):
        self.assertIsNone(self.route().refusal())

    def test_an_unmeasured_settle_time_is_refused_with_the_way_out(self):
        with mock.patch.object(api_credit, "LAG_SETTLE_MEASURED", None):
            why = self.route().refusal()

        self.assertIn("LAG_SETTLE_SECONDS", why)
        self.assertIn(self.ledger + api_credit.MEASURING_SUFFIX, why)
        self.assertIn("remove", why)

    def test_the_measuring_marker_lets_the_measurement_run_start(self):
        with open(self.ledger + api_credit.MEASURING_SUFFIX, "w",
                  encoding="utf-8"):
            pass
        with mock.patch.object(api_credit, "LAG_SETTLE_MEASURED", None):
            self.assertIsNone(self.route().refusal())

    def test_a_model_without_a_price_is_refused(self):
        self.assertIn("no price", self.route("claude-nope-9").refusal())

    def test_a_poisoned_ledger_is_refused(self):
        api_credit.poison(self.ledger, "a reply cost more")

        why = self.route().refusal()

        self.assertIn("poisoned", why)
        self.assertIn("a reply cost more", why)

    def test_a_ledger_at_its_ceiling_is_refused(self):
        api_credit.record(self.ledger, NOW, "claude-opus-5-5", 100.0, "old")

        self.assertIn("no credit left", self.route().refusal())

    def test_a_balance_under_one_requests_reservation_is_refused(self):
        # Row F1430, measured on 2026-12-09: with $8.35 left a run on Opus
        # started, and the forwarder refused its request that sent thinking
        # back, which would have reserved $7.56, with $5.63 above the
        # margin.
        self.set_credit(8.35 - api_credit.MARGIN_MICRO / 1e6)

        why = self.route().refusal()

        for needle in ("$8.35 left", "$2.72 is kept back",
                       "api/claude-opus-5-5 reserves up to $7.56"):
            self.assertIn(needle, why)

    def test_a_balance_that_covers_one_reservation_is_not_refused(self):
        # What is left less the largest reservation is the margin itself,
        # which the forwarder admits (api_credit.admissible); a micro-dollar
        # less it refuses.
        self.set_credit(7.56)
        self.assertIsNone(self.route().refusal())
        self.set_credit(7.559999)
        self.assertIn("reserves up to $7.56", self.route().refusal())

    def test_a_cheaper_model_needs_less_left(self):
        # The reservation is the model's: Sonnet's largest is $3.78, so the
        # balance that refuses Opus starts Sonnet.
        self.set_credit(3.78)
        self.assertIsNone(self.route(model="claude-sonnet-5-5").refusal())
        self.assertIn("reserves up to $7.56", self.route().refusal())

    def test_unconfirmed_spend_that_leaves_no_room_for_one_is_refused(self):
        # The forwarder also holds what the Console has not confirmed, with
        # the request's reservation, to api_credit.UNREAD_MAX_MICRO ($54).
        api_credit.record(self.ledger, NOW, "claude-opus-5-5", 47.0, "old")

        why = self.route().refusal()

        for needle in ("$47.00", "has not confirmed", "$54.00",
                       "reserves up to $7.56"):
            self.assertIn(needle, why)

    def test_the_purchased_balance_is_not_reachable(self):
        # The Console's promotional balance is the pool; the purchased
        # dollars beside it are recorded and never spent toward. A reading
        # that shows the promotion at or below the margin leaves the ledger
        # believing nothing is left, whatever the purchased balance holds.
        start = datetime.datetime(2026, 11, 7, 1, 46, 14, tzinfo=UTC)
        end = datetime.datetime(2026, 12, 10, tzinfo=UTC)
        for left_micro in (api_credit.MARGIN_MICRO,
                           api_credit.MARGIN_MICRO - 1,
                           api_credit.MARGIN_MICRO // 2, 0):
            with self.subTest(promo_left_micro=left_micro):
                ledger = os.path.join(self.dir.name,
                                      "ledger-%d.jsonl" % left_micro)
                api_credit.record_reading(
                    ledger, start, end, left_micro, NOW)
                route = api_route.ApiRoute(
                    "claude-opus-5-5", "run-1",
                    os.path.join(self.dir.name, "proxy.log"),
                    ledger=ledger, key_file=self.key,
                    upstream=fake_upstream, now=lambda: NOW)

                self.assertIn("no credit left", route.refusal())

    def test_the_proxy_refuses_what_the_promotion_less_the_margin_cannot_pay(
            self):
        start = datetime.datetime(2026, 11, 7, 1, 46, 14, tzinfo=UTC)
        end = datetime.datetime(2026, 12, 10, tzinfo=UTC)
        api_credit.record_reading(
            self.ledger, start, end, api_credit.MARGIN_MICRO + 1, NOW)
        route = self.route()
        route.start()
        self.addCleanup(route.stop)

        status = self.post(route)

        self.assertEqual(status, 403)
        self.assertIn("exhausted", self.reply_text)

    def test_a_route_with_unaudited_runs_is_refused(self):
        for _ in range(api_audit.MAX_UNAUDITED):
            api_audit.note_unaudited(self.ledger)

        self.assertIn("not audited", self.route().refusal())

    def test_starting_a_route_counts_its_run_as_unaudited(self):
        # Counted at the start, so a run that dies before its audit stays
        # counted; only an audit that reads the Console clears it.
        route = self.route()
        route.start()
        self.addCleanup(route.stop)

        self.assertEqual(api_audit.load(self.ledger)["unaudited"], 1)

    def test_three_runs_that_never_audited_refuse_the_fourth(self):
        for _ in range(api_audit.MAX_UNAUDITED):
            route = self.route()
            route.start()
            route.stop()

        self.assertIn("not audited", self.route().refusal())

    def test_a_malformed_audit_state_is_a_refusal_not_a_crash(self):
        with open(self.ledger + api_audit.AUDIT_SUFFIX, "w",
                  encoding="utf-8") as f:
            f.write('{"unaudited": 0, "short": false, "baseline": 7}\n')

        self.assertIn("audit", self.route().refusal())

    def test_a_route_with_few_unaudited_runs_is_not_refused(self):
        api_audit.note_unaudited(self.ledger)

        self.assertIsNone(self.route().refusal())

    def test_a_time_past_the_windows_end_refuses_the_start(self):
        late = datetime.datetime(2026, 12, 10, tzinfo=UTC)
        route = api_route.ApiRoute(
            "claude-opus-5-5", "run-1",
            os.path.join(self.dir.name, "proxy.log"), ledger=self.ledger,
            key_file=self.key, upstream=fake_upstream,
            now=lambda: late)

        self.assertIn("does not hold", route.refusal())

    def test_an_unknown_credit_window_refuses_the_start(self):
        os.unlink(self.ledger + api_credit.WINDOW_SUFFIX)

        self.assertIn("window is unknown", self.route().refusal())

    def test_a_newer_console_reading_below_the_margin_refuses_the_start(self):
        # The ledger holds nothing of the spend the Console shows.
        start = datetime.datetime(2026, 11, 7, 1, 46, 14, tzinfo=UTC)
        api_credit.record_reading(
            self.ledger, start, datetime.datetime(2026, 12, 10, tzinfo=UTC),
            api_credit.MARGIN_MICRO - 1, NOW)

        self.assertIn("no credit left", self.route().refusal())

    def test_a_largest_request_over_a_runs_limit_is_refused(self):
        # The forwarder refuses a request that takes its run past
        # RUN_MAX_MICRO, and the largest request at Fable's prices reserves
        # more than that by itself.
        why = self.route("claude-fable-5").refusal()

        self.assertIsNotNone(why)
        for needle in ("api/claude-fable-5 reserves up to $18.90",
                       "$18.00 a run may use"):
            self.assertIn(needle, why)

    def test_no_reason_of_the_forwarders_rule_admits_a_launch(self):
        # The reasons admissible gives, and ones it might give one day (an
        # empty one, a falsy one, another case): the forwarder refuses a
        # request on each, so each refuses the launch. None admits.
        def admitted(reason):
            with mock.patch.object(api_credit, "admissible",
                                   return_value=reason):
                return self.route().refusal() is None

        known = ("unmeasured", "unread", "credit", None)
        gate_adversary.assert_reasons_handled(
            self, admitted, known[:3], known)

    def test_a_ledger_under_its_ceiling_is_not(self):
        # $62.72 is left, and the $40 the Console has not confirmed leaves
        # room for one request under the $54 that may be unconfirmed.
        api_credit.record(self.ledger, NOW, "claude-opus-5-5", 40.0, "old")

        self.assertIsNone(self.route().refusal())

    def test_an_unreadable_ledger_is_refused(self):
        with open(self.ledger, "w", encoding="utf-8") as f:
            f.write("not json\n")

        self.assertIn("cannot", self.route().refusal())

    def test_a_missing_key_file_is_refused_without_reading_it(self):
        os.remove(self.key)

        self.assertIn("key file", self.route().refusal())


def console_reply(*tranches):
    return {"amount": PURCHASED_CENTS + sum(
                t["remaining_amount_minor_units"] for t in tranches),
            "amount_without_scoped_credits": PURCHASED_CENTS,
            "tranches": [{"remaining_amount_minor_units": PURCHASED_CENTS,
                          "expires_at": "2027-11-01T00:00:00Z"}],
            "promo_tranches": list(tranches)}


def tranche(left_cents, granted_at="2026-11-07T01:46:14.123456Z",
            expires_at="2026-12-10T00:00:00Z"):
    return {"remaining_amount_minor_units": left_cents,
            "granted_amount_minor_units": 20000, "granted_at": granted_at,
            "expires_at": expires_at, "scope": "api", "name": "API credit"}


class FakeConsole(io.BytesIO):
    """A reply of the Console, as urllib.request.urlopen gives it."""

    def __init__(self, body, url):
        super().__init__(body.encode())
        self.url = url
        self.headers = {"Content-Type": "application/json"}

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        return False


class PurchasedBalanceTest(RouteCase):
    """F1152 (russ, 2026-10-27, docs/rules/process/non-perishable-credits.md;
    2026-11-20: "Spend promotional deliberately"): the production path from
    the Console's reply (console_balance.py read --record) to the route's
    refusal and the forwarder's admission never counts the purchased
    balance, however large, nor an expired promotional tranche."""

    # The ledger's reading is the one record() takes from the Console.
    CREDIT_USD = None

    def setUp(self):
        super().setUp()
        self.cookies = os.path.join(self.dir.name, "cookies")
        with open(self.cookies, "w", encoding="utf-8") as f:
            f.write("sessionKey=SECRETVALUE; lastActiveOrg=%s\n" % ORG)
        os.chmod(self.cookies, 0o600)

    def record(self, reply):
        """console_balance.py read --record on `reply`, read at NOW."""
        out, err = io.StringIO(), io.StringIO()
        code = console_balance.main(
            ["read", "--record", "--cookies", self.cookies,
             "--ledger", self.ledger],
            opener=lambda request, timeout: FakeConsole(
                json.dumps(reply), request.full_url),
            stdout=out, stderr=err, now=NOW)
        return code, out.getvalue(), err.getvalue()

    def test_a_large_purchased_balance_beside_a_small_promotion_refuses(self):
        # $1.00 of the promotion is left, under the margin kept back.
        code, out, _ = self.record(console_reply(tranche(100)))

        self.assertEqual(code, 0)
        self.assertIn("purchased $100000.00", out)
        self.assertEqual(api_credit.remaining_micro(self.ledger, NOW),
                         1_000_000)
        self.assertIn("no credit left", self.route().refusal())
        route = self.route()
        route.start()
        self.addCleanup(route.stop)
        self.assertEqual(self.post(route), 403)
        self.assertIn("exhausted", self.reply_text)

    def test_the_forwarder_admits_up_to_the_promotion_alone(self):
        # The control: $50.00 of the promotion left, so a $0.014 call is
        # admitted, and what is left to admit against is the promotion's
        # remainder less the call, never the purchased dollars.
        self.assertEqual(self.record(console_reply(tranche(5000)))[0], 0)
        route = self.route()
        self.assertIsNone(route.refusal())
        route.start()
        self.addCleanup(route.stop)

        self.assertEqual(self.post(route), 200)
        route.stop()
        self.assertEqual(api_credit.remaining_micro(self.ledger, NOW),
                         50_000_000 - round(SSE_COST * 1e6))

    def test_a_reply_with_no_promotional_tranche_refuses(self):
        code, _, err = self.record(console_reply())

        self.assertEqual(code, 1)
        self.assertIn("expected shape", err)
        self.assertIn("window is unknown", self.route().refusal())

    def test_an_expired_tranche_is_not_counted(self):
        # A tranche that expired before the reading, $150.00 still on it,
        # alone or beside a live one with $1.00 left: what is admitted
        # against is never the expired tranche's remainder. parse_balance
        # records the tranches that expire first, so in both cases the
        # window recorded is the expired one's, and the route and the
        # forwarder refuse because it does not hold the time. The "beside
        # a live one" case pins a loss, the live $1.00 refused too, until
        # F1165 lands (docs/plan/notes/f1152-promo-credit.md).
        expired = tranche(15000, granted_at="2026-10-01T00:00:00.5Z",
                          expires_at="2026-11-05T00:00:00Z")
        for name, tranches in (("alone", (expired,)),
                               ("beside a live one",
                                (expired, tranche(100)))):
            with self.subTest(name):
                for suffix in (api_credit.READING_SUFFIX,
                               api_credit.WINDOW_SUFFIX):
                    if os.path.exists(self.ledger + suffix):
                        os.unlink(self.ledger + suffix)
                self.record(console_reply(*tranches))

                why = self.route().refusal()

                self.assertIn("does not hold", why)
                self.assertNotIn("150.00", why)
                with self.assertRaisesRegex(api_credit.CreditError,
                                            "does not hold"):
                    api_credit.remaining_micro(self.ledger, NOW)
                route = self.route()
                route.start()
                self.addCleanup(route.stop)
                status = self.post(route)
                route.stop()
                self.assertEqual(status, 503)
                self.assertIn("does not hold", self.reply_text)
                self.assertNotIn("150.00", self.reply_text)


class AuditTest(RouteCase):
    """audit() runs after stop(), on the ledger the run wrote."""

    def route_with(self, audit):
        return api_route.ApiRoute(
            "claude-opus-5-5", "run-1",
            os.path.join(self.dir.name, "proxy.log"), ledger=self.ledger,
            key_file=self.key, upstream=fake_upstream, now=lambda: NOW,
            audit=audit)

    def test_the_audit_is_asked_about_the_runs_own_ledger(self):
        seen = []

        def audit(ledger):
            seen.append(ledger)
            return 0, "audit ok: matched"

        result = self.route_with(audit).audit()

        self.assertEqual(seen, [self.ledger])
        self.assertEqual(result, (0, "audit ok: matched"))

    def test_a_poisoned_audit_comes_back_with_its_reason(self):
        result = self.route_with(lambda ledger: (3, "gap")).audit()

        self.assertEqual(result, (3, "gap"))


class LifecycleTest(RouteCase):

    def test_the_child_environment_names_the_proxy_and_holds_no_secret(self):
        route = self.route()
        route.start()
        self.addCleanup(route.stop)

        env = route.env()

        self.assertRegex(env["ANTHROPIC_BASE_URL"],
                         r"^http://127\.0\.0\.1:\d+$")
        self.assertEqual(env["ANTHROPIC_DEFAULT_HAIKU_MODEL"],
                         api_route.HAIKU)
        self.assertEqual(env["CLAUDE_CODE_DISABLE_EXPERIMENTAL_BETAS"], "1")
        # foreman passes these names into the sandbox by NAMES; a variable
        # env() sets and NAMES lacks never reaches the CLI.
        self.assertEqual(set(api_route.NAMES), set(env))
        self.assertNotIn("ANTHROPIC_API_KEY", env)
        self.assertNotIn(route.proxy.token, json.dumps(env))
        self.assertNotIn(SENTINEL, json.dumps(env))

    def test_the_token_is_handed_over_by_a_helper_that_reads_a_private_file(
            self):
        # The CLI asks apiKeyHelper for its key
        # (https://code.claude.com/docs/en/llm-gateway-connect, "Rotate
        # credentials with apiKeyHelper"), so the token is in a file only its
        # user reads, not in any environment or argv.
        route = self.route()
        route.start()
        self.addCleanup(route.stop)

        settings = route.settings()

        self.assertEqual(self.helper_output(route), route.proxy.token)
        self.assertNotIn(route.proxy.token, settings)
        mode = stat.S_IMODE(os.stat(route.token_path).st_mode)
        self.assertEqual(mode, 0o600)
        self.assertEqual(os.path.dirname(route.token_path), self.dir.name)

    def test_stop_removes_the_token_file(self):
        route = self.route()
        route.start()
        self.assertTrue(os.path.exists(route.token_path))

        route.stop()

        self.assertFalse(os.path.exists(route.token_path))

    def test_a_stale_token_file_refuses_the_start_and_stays(self):
        route = self.route()
        with open(route.token_path, "w", encoding="utf-8") as f:
            f.write("stale\n")
        threads = threading.active_count()

        with self.assertRaises(FileExistsError):
            route.start()
        route.stop()

        with open(route.token_path, encoding="utf-8") as f:
            self.assertEqual(f.read(), "stale\n")
        self.assertEqual(threading.active_count(), threads)

    def test_a_request_with_the_token_is_charged_to_the_run(self):
        route = self.route()
        route.start()
        self.addCleanup(route.stop)

        self.assertEqual(self.post(route), 200)
        route.stop()

        self.assertAlmostEqual(route.cost(), SSE_COST)
        self.assertEqual(api_credit.run_spent(self.ledger, "other"), 0.0)

    def test_stop_ends_the_serving_thread_and_may_be_repeated(self):
        route = self.route()
        route.start()
        thread = route.proxy.thread

        route.stop()
        route.stop()

        self.assertFalse(thread.is_alive())

    def test_a_route_that_never_started_stops_quietly(self):
        self.route().stop()

    def test_the_cost_of_a_run_that_sent_nothing_is_zero(self):
        route = self.route()
        route.start()
        route.stop()

        self.assertEqual(route.cost(), 0.0)


if __name__ == "__main__":
    unittest.main()
