# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for api_proxy.py: the local forwarder that keeps the Anthropic API
key out of the sandbox (plan step F611). A fake upstream stands in for
api.anthropic.com; no test reaches the network or holds a real key."""

import contextlib
import datetime
import fcntl
import http.client
import io
import json
import os
import selectors
import socket
import sys
import tempfile
import threading
import unittest
from unittest import mock

import api_credit
import api_proxy
import gate_adversary
import hermetic_home

SENTINEL = "sk-ant-SENTINELKEY-0123456789"
UTC = datetime.timezone.utc
NOW = datetime.datetime(2026, 11, 8, 12, 0, 0, tzinfo=UTC)
PRICES = {"claude-opus-5-5": {
    "input": 10.0, "output": 50.0, "cache_write": 12.5, "cache_read": 1.0}}
SSE = (
    'event: message_start\n'
    'data: {"type":"message_start","message":{"model":"claude-opus-5-5",'
    '"usage":{"input_tokens":1000,"cache_creation_input_tokens":2000,'
    '"cache_read_input_tokens":4000,"output_tokens":1}}}\n\n'
    'event: message_delta\n'
    'data: {"type":"message_delta","usage":{"output_tokens":500}}\n\n'
    'event: message_stop\n'
    'data: {"type":"message_stop"}\n\n')
# 1000 * 10 + 2000 * 12.5 + 4000 * 1 + 500 * 50 = 64000 per million tokens.
SSE_COST = 0.064
BODY = {"model": "claude-opus-5-5", "messages": [], "max_tokens": 10000}

setUpModule = hermetic_home.set_up_module
tearDownModule = hermetic_home.tear_down_module


def reserve_of(body, overhead=0):
    """A request's reserve by the documented formula, typed out here:
    max_tokens at the output price (50) plus, at the highest input-side
    price (the cache write, 12.5), a token per byte of the body that goes
    upstream (with service_tier standard_only) and the `overhead` tokens
    the bytes do not bound, the two together at most 1,000,000; in whole
    micro-dollars rounded up, as dollars."""
    sent = dict(body, service_tier="standard_only")
    prompt = min(len(json.dumps(sent, separators=(",", ":"),
                                ensure_ascii=False).encode()) + overhead,
                 1_000_000)
    micro = body["max_tokens"] * 50 + prompt * 12.5
    return -(-micro // 1) / 1e6


RESERVE = reserve_of(BODY)


class FakeUpstream:
    """Records the requests and answers with a scripted reply."""

    def __init__(self, status=200, body=SSE,
                 content_type="text/event-stream"):
        self.status, self.body, self.content_type = status, body, content_type
        self.headers, self.fail, self.raises = {}, None, None
        self.requests = []

    def __call__(self, method, path, headers, body):
        self.requests.append((method, path, dict(headers), body))
        if self.raises is not None:
            raise self.raises
        return FakeReply(self.status, self.body, self.content_type,
                         self.headers, self.fail)


class FakeReply:
    def __init__(self, status, body, content_type, headers=None, fail=None):
        self.status = status
        self._body = body.encode()
        self.content_type = content_type
        self.headers = headers or {}
        self.fail = fail
        self._pos = 0

    def read1(self, size):
        chunk = self._body[self._pos:self._pos + size]
        self._pos += len(chunk)
        if not chunk and self.fail is not None:
            raise self.fail
        return chunk

    def close(self):
        pass


class FailingWriter:
    """The handler's wfile, failing every write after the first `allowed`:
    a client that went away at a known point, with no timing involved."""

    def __init__(self, inner, allowed):
        self.inner, self.allowed = inner, allowed

    def write(self, data):
        if self.allowed == 0:
            raise BrokenPipeError("the client went away")
        self.allowed -= 1
        return self.inner.write(data)

    def flush(self):
        self.inner.flush()

    @property
    def closed(self):
        return self.inner.closed

    def close(self):
        self.inner.close()


def failing_client(allowed):
    """Patches the handler so its client fails after `allowed` writes
    (StreamRequestHandler.setup makes wfile; socketserver docs)."""
    setup = api_proxy.Handler.setup

    def wrapped(handler):
        setup(handler)
        handler.wfile = FailingWriter(handler.wfile, allowed)
    return mock.patch.object(api_proxy.Handler, "setup", wrapped)


class ProxyCase(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.key = os.path.join(self.dir.name, "anthropic.key")
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")
        self.log = os.path.join(self.dir.name, "proxy.log")
        self.set_credit(100.0)
        # The per-run limit is tested on its own; the others' requests may
        # reserve more than it allows.
        for name in ("RUN_MAX_MICRO", "UNREAD_MAX_MICRO"):
            patch = mock.patch.object(api_credit, name, 10**12)
            patch.start()
            self.addCleanup(patch.stop)
        # The settle time is measured, for these tests (the gate has its
        # own below).
        patch = mock.patch.object(api_credit, "LAG_SETTLE_MEASURED",
                                  "2026-11-09")
        patch.start()
        self.addCleanup(patch.stop)
        self.write_key(SENTINEL)
        self.upstream = FakeUpstream()

    def set_credit(self, usd, read_at=None):
        """The Console's reading: `usd` to spend above the margin kept
        back, as of `read_at` (the window's start by default)."""
        start = datetime.datetime(2026, 11, 7, 1, 46, 14, tzinfo=UTC)
        api_credit.record_reading(
            self.ledger, start, datetime.datetime(2026, 12, 10, tzinfo=UTC),
            round(usd * 1e6) + api_credit.MARGIN_MICRO, read_at or start)

    def write_key(self, text):
        with open(self.key, "w", encoding="utf-8") as f:
            f.write(text + "\n")
        os.chmod(self.key, 0o600)

    def start(self, ceiling=None, prices=PRICES, run="run-1", now=NOW):
        if ceiling is not None:
            self.set_credit(ceiling)
        proxy = api_proxy.Proxy(
            key_file=self.key, ledger=self.ledger, prices=prices,
            upstream=self.upstream, run=run, log_path=self.log,
            now=now if callable(now) else (lambda: now))
        proxy.start()
        self.addCleanup(proxy.stop)
        return proxy

    def post(self, proxy, path="/v1/messages?beta=true", token=None,
             body=None, headers=None):
        conn = http.client.HTTPConnection("127.0.0.1", proxy.port)
        data = json.dumps(body or BODY)
        send = {"content-type": "application/json",
                "x-api-key": proxy.token if token is None else token}
        send.update(headers or {})
        conn.request("POST", path, body=data, headers=send)
        reply = conn.getresponse()
        text = reply.read().decode()
        conn.close()
        return reply.status, text

    def post_cut(self, proxy, body=None):
        """Posts for a client whose connection fails under it."""
        try:
            return self.post(proxy, body=body)
        except (OSError, http.client.HTTPException):
            return None, ""

    def raw(self, proxy, data):
        """Sends raw bytes; returns the reply's first line."""
        with socket.create_connection(("127.0.0.1", proxy.port)) as sock:
            sock.sendall(data)
            return sock.makefile("rb").readline().decode()

    def spent(self):
        return api_credit.spent(
            self.ledger, datetime.datetime(2026, 11, 7, tzinfo=UTC),
            datetime.datetime(2026, 12, 7, tzinfo=UTC))


class AccessTest(ProxyCase):

    def test_it_listens_on_loopback_on_an_ephemeral_port(self):
        proxy = self.start()

        self.assertEqual(proxy.server.server_address[0], "127.0.0.1")
        self.assertGreater(proxy.port, 1023)

    def test_a_request_without_the_runs_token_is_refused_unforwarded(self):
        proxy = self.start()

        for token in ("", "wrong", SENTINEL):
            status, _ = self.post(proxy, token=token)
            self.assertEqual(status, 401)
        self.assertEqual(self.upstream.requests, [])

    def test_the_token_differs_per_run(self):
        first = self.start()
        second = api_proxy.Proxy(
            key_file=self.key, ledger=self.ledger, prices=PRICES,
            upstream=self.upstream, run="r2",
            log_path=self.log, now=lambda: NOW)
        self.addCleanup(second.server.server_close)

        self.assertNotEqual(first.token, second.token)
        self.assertGreaterEqual(len(first.token), 32)

    def test_only_the_messages_paths_are_forwarded(self):
        proxy = self.start()

        for path in ("/v1/complete", "/v1/messages/../models",
                     "/v1/messages?beta=true&x=1", "//evil.example/v1/messages",
                     "http://evil.example/v1/messages", "/v1/files"):
            status, _ = self.post(proxy, path=path)
            self.assertEqual(status, 404, path)
        self.assertEqual(self.upstream.requests, [])

    def test_count_tokens_is_forwarded_without_a_charge(self):
        self.upstream.body = '{"input_tokens": 12}'
        self.upstream.content_type = "application/json"
        proxy = self.start()

        status, _ = self.post(proxy, path="/v1/messages/count_tokens")

        self.assertEqual(status, 200)
        self.assertEqual(self.upstream.requests[0][1],
                         "/v1/messages/count_tokens")
        self.assertEqual(self.spent(), 0.0)


class ForwardTest(ProxyCase):

    def test_the_real_key_replaces_the_clients_and_the_host_is_fixed(self):
        proxy = self.start()

        status, text = self.post(
            proxy, headers={"authorization": "Bearer other",
                            "anthropic-version": "2023-06-01",
                            "host": "evil.example"})

        self.assertEqual(status, 200)
        self.assertEqual(text, SSE)
        method, path, headers, _ = self.upstream.requests[0]
        self.assertEqual((method, path), ("POST", "/v1/messages?beta=true"))
        self.assertEqual(headers["x-api-key"], SENTINEL)
        self.assertEqual(headers["anthropic-version"], "2023-06-01")
        self.assertNotIn("authorization", headers)
        self.assertNotIn("host", headers)
        self.assertEqual(api_proxy.UPSTREAM_HOST, "api.anthropic.com")

    def test_the_key_is_read_at_each_request(self):
        proxy = self.start()
        self.post(proxy)
        self.write_key("sk-ant-ROTATED")

        self.post(proxy)

        self.assertEqual(self.upstream.requests[0][2]["x-api-key"], SENTINEL)
        self.assertEqual(self.upstream.requests[1][2]["x-api-key"],
                         "sk-ant-ROTATED")

    def test_a_missing_key_fails_closed_and_charges_nothing(self):
        proxy = self.start()
        os.remove(self.key)

        status, text = self.post(proxy)

        self.assertEqual(status, 503)
        self.assertEqual(self.upstream.requests, [])
        self.assertFalse(os.path.exists(self.ledger))
        self.assertNotIn(SENTINEL, text)

    def test_no_output_holds_the_key(self):
        proxy = self.start()
        self.post(proxy)
        os.remove(self.key)
        _, text = self.post(proxy)

        for path in (self.ledger, self.log):
            with open(path, encoding="utf-8") as f:
                self.assertNotIn(SENTINEL, f.read())
        self.assertNotIn(SENTINEL, text)

    def test_the_body_goes_up_compact_in_utf8(self):
        # The bytes the reserve counts are the bytes sent: no spaces, and a
        # character in its UTF-8 bytes, not a 6-byte \uXXXX escape, so a
        # body under the API's limit stays under it.
        body = {**BODY, "messages": [{"role": "user", "content": "caf\u00e9"}]}
        proxy = self.start()

        self.post(proxy, body=body)

        self.assertEqual(self.upstream.requests[0][3], json.dumps(
            dict(body, service_tier="standard_only"), separators=(",", ":"),
            ensure_ascii=False).encode())

    def test_a_lone_surrogate_goes_up_escaped(self):
        # JSON lets a string hold "\ud800", which has no UTF-8 bytes: the
        # body goes up in ASCII escapes.
        body = {**BODY, "messages": [{"role": "user", "content": "\ud800"}]}
        proxy = self.start()

        status, _ = self.post(proxy, body=body)

        self.assertEqual(status, 200)
        self.assertEqual(self.upstream.requests[0][3], json.dumps(
            dict(body, service_tier="standard_only"),
            separators=(",", ":")).encode())


class LedgerTest(ProxyCase):

    def test_a_streamed_reply_is_charged_by_its_usage(self):
        proxy = self.start()

        self.post(proxy)

        self.assertAlmostEqual(self.spent(), SSE_COST)
        with open(self.ledger, encoding="utf-8") as f:
            row = json.loads(f.readline())
        self.assertEqual(row["model"], "claude-opus-5-5")
        self.assertEqual(row["run"], "run-1")

    def test_a_plain_json_reply_is_charged_by_its_usage(self):
        self.upstream.content_type = "application/json"
        self.upstream.body = json.dumps({
            "model": "claude-opus-5-5",
            "usage": {"input_tokens": 100, "output_tokens": 10}})
        proxy = self.start()

        self.post(proxy)

        self.assertAlmostEqual(self.spent(), (100 * 10 + 10 * 50) / 1e6)

    def test_an_unknown_model_is_refused_not_charged_as_zero(self):
        proxy = self.start()

        status, text = self.post(proxy, body={"model": "claude-new-9"})

        self.assertEqual(status, 400)
        self.assertIn("price", text)
        self.assertEqual(self.upstream.requests, [])

    def test_an_error_reply_costs_nothing(self):
        self.upstream.status = 529
        self.upstream.content_type = "application/json"
        self.upstream.body = '{"type":"error"}'
        proxy = self.start()

        status, _ = self.post(proxy)

        self.assertEqual(status, 529)
        self.assertEqual(self.spent(), 0.0)

    def test_concurrent_requests_all_reach_the_ledger(self):
        proxy = self.start()
        threads = [threading.Thread(target=self.post, args=(proxy,))
                   for _ in range(8)]
        for t in threads:
            t.start()
        for t in threads:
            t.join()

        with open(self.ledger, encoding="utf-8") as f:
            costs = [row for row in map(json.loads, f) if "cost_usd" in row]
        self.assertEqual(len(costs), 8)
        self.assertAlmostEqual(self.spent(), 8 * SSE_COST)


class CeilingTest(ProxyCase):

    def test_the_next_request_is_refused_at_the_ceiling(self):
        api_credit.record(self.ledger, NOW, "claude-opus-5-5", 5.0, "earlier")
        proxy = self.start(ceiling=5.0)

        status, text = self.post(proxy)

        self.assertEqual(status, 403)
        self.assertIn("exhausted", text)
        self.assertEqual(self.upstream.requests, [])

    def test_a_newer_lower_console_reading_refuses_what_the_ledger_allows(
            self):
        # Spend the ledger never saw: the Console is the authority.
        proxy = self.start(ceiling=5.0)
        self.set_credit(0.0, read_at=NOW)

        status, text = self.post(proxy)

        self.assertEqual(status, 403)
        self.assertIn("exhausted", text)
        self.assertEqual(self.upstream.requests, [])

    def test_a_runs_settled_cost_counts_toward_its_limit(self):
        limit = round(RESERVE * 1.5 * 1e6)
        api_credit.record(self.ledger, NOW, "claude-opus-5-5",
                          limit / 1e6 - RESERVE / 2, "run-1")
        with mock.patch.object(api_credit, "RUN_MAX_MICRO", limit):
            proxy = self.start(ceiling=100.0)

            status, text = self.post(proxy)

        self.assertEqual(status, 403)
        self.assertIn("run limit", text)

    def test_below_the_ceiling_the_request_goes_through(self):
        api_credit.record(self.ledger, NOW, "claude-opus-5-5", 4.0, "earlier")
        proxy = self.start(ceiling=5.0)

        status, _ = self.post(proxy)

        self.assertEqual(status, 200)

    def test_an_unreadable_ledger_fails_closed(self):
        with open(self.ledger, "w", encoding="utf-8") as f:
            f.write("garbage\n")
        proxy = self.start()

        status, _ = self.post(proxy)

        self.assertEqual(status, 503)
        self.assertEqual(self.upstream.requests, [])


class MeasuredRunCapTest(ProxyCase):

    def setUp(self):
        limits = {name: getattr(api_credit, name)
                  for name in ("RUN_MAX_MICRO", "UNREAD_MAX_MICRO")}
        super().setUp()
        # Exercise the live bounds, not ProxyCase's unrelated-test allowance.
        for name, value in limits.items():
            patch = mock.patch.object(api_credit, name, value)
            patch.start()
            self.addCleanup(patch.stop)

    def test_a_run_spent_279_admits_a_756_reservation(self):
        api_credit.record(self.ledger, NOW, "claude-opus-5-5", 2.79, "run-1")
        proxy = self.start()

        reservation, error = proxy.admit("claude-opus-5-5", 7_560_000)

        self.assertIsNone(error)
        self.assertIsNotNone(reservation)
        self.assertAlmostEqual(api_credit.run_spent(self.ledger, "run-1"),
                               10.35)

    def test_a_run_at_the_measured_limit_is_refused(self):
        # ceil(maximum observed Opus run + two maximum reservations), from
        # docs/plan/notes/f1169-run-cap.md.
        api_credit.record(self.ledger, NOW, "claude-opus-5-5", 18.0, "run-1")
        proxy = self.start()

        reservation, error = proxy.admit("claude-opus-5-5", 7_560_000)

        self.assertIsNone(reservation)
        self.assertEqual(error, (403, (
            "API run limit reached: this run has spent or reserved "
            "$18.00 and this request reserves $7.56 of the $18.00 a run "
            "may use")))
        self.assertAlmostEqual(api_credit.run_spent(self.ledger, "run-1"),
                               18.0)

    def test_a_reservation_can_fill_but_not_exceed_the_measured_cap(self):
        api_credit.record(self.ledger, NOW, "claude-opus-5-5", 10.44, "run-1")
        proxy = self.start()

        reservation, error = proxy.admit("claude-opus-5-5", 7_560_000)

        self.assertIsNone(error)
        self.assertIsNotNone(reservation)
        self.assertAlmostEqual(api_credit.run_spent(self.ledger, "run-1"),
                               18.0)
        reservation, error = proxy.admit("claude-opus-5-5", 1)
        self.assertIsNone(reservation)
        self.assertEqual(error[0], 403)
        self.assertIn("API run limit reached", error[1])

    def test_the_larger_run_cap_still_refuses_insufficient_credit(self):
        self.set_credit(10.0)
        api_credit.record(self.ledger, NOW, "claude-opus-5-5", 2.79, "run-1")
        proxy = self.start()

        reservation, error = proxy.admit("claude-opus-5-5", 7_560_000)

        self.assertIsNone(reservation)
        self.assertEqual(error[0], 403)
        self.assertIn("API credit exhausted", error[1])

    def test_the_larger_run_cap_still_refuses_insufficient_unread_room(self):
        api_credit.record(self.ledger, NOW, "claude-opus-5-5", 46.5, "earlier")
        api_credit.record(self.ledger, NOW, "claude-opus-5-5", 2.79, "run-1")
        proxy = self.start()

        reservation, error = proxy.admit("claude-opus-5-5", 7_560_000)

        self.assertIsNone(reservation)
        self.assertEqual(error[0], 403)
        self.assertIn("API unread limit reached", error[1])


class KeyLeakTest(ProxyCase):

    def run_captured(self, proxy):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            try:
                status, text = self.post(proxy)
            except (OSError, http.client.HTTPException):
                status, text = None, ""
            proxy.stop()
        return status, text, err.getvalue()

    def test_a_key_with_an_inner_newline_is_unreadable_and_never_printed(self):
        self.write_key("sk-ant-SENTINELKEY\nsecond-line")
        proxy = self.start()

        status, text, err = self.run_captured(proxy)

        self.assertEqual(status, 503)
        self.assertEqual(self.upstream.requests, [])
        for out in (text, err):
            self.assertNotIn("SENTINELKEY", out)

    def test_a_key_with_odd_characters_is_unreadable(self):
        for bad in ("a b", "k\x00y", "k\u00e9y", ""):
            self.write_key(bad)
            proxy = self.start()
            self.assertIsNone(proxy.read_key(), repr(bad))

    def test_a_failed_request_prints_one_line_and_no_exception_text(self):
        proxy = self.start()
        err = io.StringIO()
        with mock.patch.object(api_proxy.Handler, "parse_request",
                               side_effect=ValueError(SENTINEL)), \
                contextlib.redirect_stderr(err):
            self.raw(proxy, b"POST /v1/messages HTTP/1.1\r\n\r\n")
            proxy.stop()

        self.assertEqual(err.getvalue(), "dcfs-api-proxy: a request failed\n")

    def test_an_internal_error_prints_no_exception_text(self):
        proxy = self.start()
        proxy.prices = None  # makes the handler raise on `in`
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            try:
                self.post(proxy)
            except (OSError, http.client.HTTPException):
                pass
            proxy.stop()

        self.assertNotIn("Traceback", err.getvalue())
        self.assertNotIn("NoneType", err.getvalue())


class FailurePathTest(ProxyCase):

    def test_a_missing_content_length_is_411(self):
        proxy = self.start()
        line = self.raw(proxy, ("POST /v1/messages HTTP/1.1\r\nx-api-key: %s"
                                "\r\n\r\n" % proxy.token).encode())
        self.assertIn(" 411 ", line)

    def test_a_malformed_or_negative_length_is_411(self):
        proxy = self.start()
        for length in ("1_0", "-5", "+3", "\u0661"):
            line = self.raw(proxy, ("POST /v1/messages HTTP/1.1\r\nx-api-key:"
                                    " %s\r\nContent-Length: %s\r\n\r\n"
                                    % (proxy.token, length)).encode())
            self.assertIn(" 411 ", line, length)

    def test_a_body_over_the_limit_is_413(self):
        proxy = self.start()
        line = self.raw(proxy, ("POST /v1/messages HTTP/1.1\r\nx-api-key: %s"
                                "\r\nContent-Length: %d\r\n\r\n"
                                % (proxy.token,
                                   api_proxy.MAX_BODY + 1)).encode())
        self.assertIn(" 413 ", line)
        self.assertEqual(self.upstream.requests, [])

    def test_a_body_the_api_takes_is_not_refused_for_its_size(self):
        # Over 32 MiB, the old chosen bound, and under the API's 128 MB.
        proxy = self.start()
        big = {**BODY, "messages": [{"role": "user",
                                     "content": "x" * (33 << 20)}]}

        status, _ = self.post(proxy, body=big)

        self.assertEqual(status, 200)

    def test_a_request_with_no_model_is_400(self):
        proxy = self.start()
        for body in ({"messages": []}, {"model": ["x"]}, {"model": {"a": 1}},
                     [1, 2]):
            status, _ = self.post(proxy, body=body)
            self.assertEqual(status, 400, body)
        self.assertEqual(self.upstream.requests, [])

    def test_a_duplicate_model_key_cannot_split_the_parsers(self):
        proxy = self.start()
        text = ('{"model": "claude-new-9", "model": "claude-opus-5-5", '
                '"max_tokens": 10}')
        conn = http.client.HTTPConnection("127.0.0.1", proxy.port)
        conn.request("POST", "/v1/messages", body=text, headers={
            "x-api-key": proxy.token, "content-type": "application/json"})
        conn.getresponse().read()
        conn.close()

        for _, _, _, body in self.upstream.requests:
            self.assertEqual(json.loads(body)["model"], "claude-opus-5-5")
            self.assertEqual(body.count(b'"model"'), 1)

    def test_an_upstream_failure_is_502_and_charges_nothing(self):
        self.upstream.raises = ConnectionRefusedError("down")
        proxy = self.start()

        status, text = self.post(proxy)

        self.assertEqual(status, 502)
        self.assertEqual(self.spent(), 0.0)

    def test_an_empty_key_file_is_503(self):
        self.write_key("")
        proxy = self.start()

        status, _ = self.post(proxy)

        self.assertEqual(status, 503)
        self.assertEqual(self.upstream.requests, [])

    def test_an_unknown_credit_window_is_503_and_sends_nothing(self):
        os.unlink(self.ledger + api_credit.WINDOW_SUFFIX)
        proxy = self.start()

        status, _ = self.post(proxy)

        self.assertEqual(status, 503)
        self.assertEqual(self.upstream.requests, [])

    def test_a_time_past_the_windows_end_is_503_and_sends_nothing(self):
        late = datetime.datetime(2026, 12, 10, tzinfo=UTC)
        proxy = api_proxy.Proxy(
            key_file=self.key, ledger=self.ledger, prices=PRICES,
            upstream=self.upstream, run="run-1",
            log_path=self.log, now=lambda: late)
        proxy.start()
        self.addCleanup(proxy.stop)

        status, _ = self.post(proxy)

        self.assertEqual(status, 503)
        self.assertEqual(self.upstream.requests, [])

    def test_a_truncated_stream_charges_what_was_seen(self):
        self.upstream.fail = http.client.IncompleteRead(b"")
        proxy = self.start()

        try:
            self.post(proxy)
        except (OSError, http.client.HTTPException):
            pass

        self.assertAlmostEqual(self.spent(), SSE_COST)

    def test_a_client_that_disconnects_is_still_charged(self):
        self.upstream.body = SSE + "x" * 2_000_000
        proxy = self.start()
        with socket.create_connection(("127.0.0.1", proxy.port)) as sock:
            data = json.dumps(BODY)
            sock.sendall(("POST /v1/messages HTTP/1.1\r\nx-api-key: %s\r\n"
                          "Content-Length: %d\r\n\r\n%s"
                          % (proxy.token, len(data), data)).encode())
            sock.recv(100)
        proxy.stop()

        self.assertAlmostEqual(self.spent(), SSE_COST)

    def test_a_plain_reply_cut_off_by_the_client_is_still_charged(self):
        # The usage is at the end of a body much longer than one read: the
        # proxy must read on after the client has gone.
        self.upstream.content_type = "application/json"
        self.upstream.body = json.dumps({
            "content": [{"type": "text", "text": "x" * 100_000}],
            "usage": {"input_tokens": 100, "output_tokens": 10}})
        proxy = self.start()

        with failing_client(allowed=1):
            self.post_cut(proxy)

        self.assertAlmostEqual(self.spent(), (100 * 10 + 10 * 50) / 1e6)

    def test_a_client_gone_before_the_headers_is_still_charged(self):
        proxy = self.start()

        with failing_client(allowed=0):
            self.post_cut(proxy)

        self.assertAlmostEqual(self.spent(), SSE_COST)

    # A prompt of 7,000 bytes, which bound the 7,000 prompt tokens SSE's
    # message_start shows: within its reserve once that prompt is seen.
    WORDY = {**BODY, "messages": [{"role": "user", "content": "x" * 7000}]}

    def assert_charged_the_reserve_and_not_poisoned(self, proxy):
        self.post_cut(proxy, body=self.WORDY)
        self.assertAlmostEqual(self.spent(), reserve_of(self.WORDY))
        # A routine break (an overloaded_error mid-stream, a reset, the
        # upstream timeout) does not stop the next request.
        self.upstream.body, self.upstream.fail = SSE, None
        status, _ = self.post(proxy)
        self.assertEqual(status, 200)

    def test_a_reply_that_ends_before_its_usage_charges_the_reserve(self):
        # Only message_start arrives: the final output count is unknown.
        self.upstream.body = SSE.split("event: message_delta")[0]
        self.upstream.fail = http.client.IncompleteRead(b"")

        self.assert_charged_the_reserve_and_not_poisoned(self.start())

    def test_a_usage_that_is_not_an_object_charges_the_reserve(self):
        self.upstream.body = SSE.replace('"usage":{"output_tokens":500}',
                                         '"usage":[500]')

        self.assert_charged_the_reserve_and_not_poisoned(self.start())

    def test_a_count_that_is_not_an_integer_charges_the_reserve(self):
        self.upstream.body = SSE.replace('"usage":{"output_tokens":500}',
                                         '"usage":{"output_tokens":"500"}')

        self.assert_charged_the_reserve_and_not_poisoned(self.start())

    def test_the_price_table_is_the_one_given_at_start(self):
        prices = {"claude-opus-5-5": dict(PRICES["claude-opus-5-5"])}
        proxy = self.start(prices=prices)
        # A change by the caller after start does not reach the proxy.
        prices["claude-opus-5-5"]["output"] = 0.0
        del prices["claude-opus-5-5"]

        status, _ = self.post(proxy)

        self.assertEqual(status, 200)
        self.assertAlmostEqual(self.spent(), SSE_COST)

    def test_a_failed_charge_poisons_the_proxy(self):
        proxy = self.start()

        with mock.patch.object(api_credit, "record",
                               side_effect=OSError("disk full")):
            self.post(proxy)
        status, text = self.post(proxy)

        self.assertEqual(status, 503)
        self.assertEqual(len(self.upstream.requests), 1)

    def test_a_poisoned_proxy_refuses_the_next_runs_too(self):
        proxy = self.start()
        with mock.patch.object(api_credit, "record",
                               side_effect=OSError("disk full")):
            self.post(proxy)
        proxy.stop()

        status, text = self.post(self.start(run="run-2"))

        self.assertEqual(status, 503)
        self.assertIn("a ledger write failed", text)
        self.assertEqual(len(self.upstream.requests), 1)

    def test_a_failed_cost_write_poisons_under_the_flock(self):
        proxy = self.start()
        poison = api_credit.poison
        held = []

        def checking(path, reason):
            fd = os.open(path + api_credit.LOCK_SUFFIX, os.O_RDWR)
            try:
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
                held.append(False)
            except BlockingIOError:
                held.append(True)
            finally:
                os.close(fd)
            return poison(path, reason)
        with mock.patch.object(api_credit, "record",
                               side_effect=OSError("disk full")), \
                mock.patch.object(api_credit, "poison", checking):
            self.post(proxy)

        self.assertEqual(held, [True])

    def test_an_unwritable_marker_still_poisons_this_proxy(self):
        proxy = self.start()
        err = io.StringIO()
        with mock.patch.object(api_credit, "record",
                               side_effect=OSError("disk full")), \
                mock.patch.object(api_credit, "poison",
                                  side_effect=OSError("disk full")), \
                contextlib.redirect_stderr(err):
            self.post(proxy)
        status, _ = self.post(proxy)

        self.assertEqual(status, 503)
        self.assertIn("poison marker", err.getvalue())

    def test_the_marker_is_written_before_the_cost_row(self):
        # A run that reads the ledger after the cost row must find the
        # marker too.
        proxy = self.start()
        record = api_credit.record
        seen = []

        def recording(path, *args, **kwargs):
            seen.append(api_credit.poisoned(path))
            return record(path, *args, **kwargs)
        with mock.patch.object(api_credit, "record", recording):
            self.post(proxy, body=dict(BODY, max_tokens=1))

        self.assertEqual(seen, [api_proxy.OVER_RESERVE])

    def test_a_marker_written_while_admit_waited_refuses(self):
        # Another proxy poisons the ledger while this one waits for its
        # flock: the check must be made under the flock.
        proxy = self.start()
        locked = api_credit.locked

        @contextlib.contextmanager
        def poisoned_meanwhile(path, *args, **kwargs):
            api_credit.poison(path, "poisoned by another run")
            with locked(path, *args, **kwargs):
                yield
        with mock.patch.object(api_credit, "locked", poisoned_meanwhile):
            status, text = self.post(proxy)

        self.assertEqual(status, 503)
        self.assertIn("poisoned by another run", text)
        self.assertEqual(self.upstream.requests, [])

    def assert_marker_refuses(self):
        self.assertIsNotNone(api_credit.poisoned(self.ledger))
        status, _ = self.post(self.start())
        self.assertEqual(status, 503)
        self.assertEqual(self.upstream.requests, [])

    def test_an_empty_marker_refuses(self):
        open(self.ledger + api_credit.POISON_SUFFIX, "w",
             encoding="utf-8").close()

        self.assert_marker_refuses()

    def test_a_directory_at_the_marker_refuses(self):
        os.mkdir(self.ledger + api_credit.POISON_SUFFIX)

        self.assert_marker_refuses()

    def test_a_marker_that_is_not_utf8_refuses(self):
        with open(self.ledger + api_credit.POISON_SUFFIX, "wb") as f:
            f.write(b"\xff\xfe")

        self.assert_marker_refuses()

    def test_a_short_reservation_write_says_it_could_not_write(self):
        proxy = self.start()

        with mock.patch.object(api_credit.os, "write", return_value=0), \
                contextlib.redirect_stderr(io.StringIO()):
            status, text = self.post(proxy)

        self.assertEqual(status, 503)
        self.assertIn("cannot be written", text)
        self.assertEqual(self.upstream.requests, [])

    def test_a_failed_log_does_not_skip_the_charge(self):
        self.log = os.path.join(self.dir.name, "nodir", "proxy.log")
        proxy = self.start()

        try:
            self.post(proxy)
        except (OSError, http.client.HTTPException):
            pass
        proxy.stop()

        self.assertAlmostEqual(self.spent(), SSE_COST)

    def test_retry_after_is_passed_on(self):
        self.upstream.status = 429
        self.upstream.content_type = "application/json"
        self.upstream.body = "{}"
        self.upstream.headers = {"retry-after": "7", "x-should-retry": "true",
                                 "set-cookie": "no"}
        proxy = self.start()
        conn = http.client.HTTPConnection("127.0.0.1", proxy.port)
        conn.request("POST", "/v1/messages",
                     body=json.dumps(BODY),
                     headers={"x-api-key": proxy.token})
        reply = conn.getresponse()
        reply.read()
        conn.close()

        self.assertEqual(reply.getheader("retry-after"), "7")
        self.assertEqual(reply.getheader("x-should-retry"), "true")
        self.assertIsNone(reply.getheader("set-cookie"))


class UnpricedUsageTest(ProxyCase):

    def test_a_request_for_an_unpriced_feature_is_refused(self):
        proxy = self.start()
        cases = (
            ({**BODY, "tools": [
                {"type": "web_search_20250305", "name": "web_search"}]}, {}),
            ({**BODY, "messages": [{"content": [
                {"type": "text", "text": "x",
                 "cache_control": {"type": "ephemeral", "ttl": "1h"}}]}]},
             {}),
            (BODY, {"anthropic-beta": "context-1m-2025-08-07"}),
        )
        for body, headers in cases:
            status, text = self.post(proxy, body=body, headers=headers)
            self.assertEqual(status, 400, body)
            self.assertIn("price", text)
        self.assertEqual(self.upstream.requests, [])

    def test_a_structured_output_format_is_refused(self):
        # Its system prompt is added upstream, of a size no doc gives.
        proxy = self.start()
        schema = {"type": "json_schema", "schema": {"type": "object"}}

        status, text = self.post(proxy, body={
            **BODY, "output_config": {"format": schema}})

        self.assertEqual(status, 400)
        self.assertIn("no price for output_config.format", text)
        self.assertEqual(self.upstream.requests, [])

    def test_strict_tool_use_is_refused(self):
        # Strict tool use is the other half of structured outputs, whose
        # added system prompt has no size on the page.
        proxy = self.start()
        tool = {"name": "x", "input_schema": {"type": "object"}}

        status, text = self.post(proxy, body={
            **BODY, "tools": [dict(tool, strict=True)]})
        statuses = [self.post(proxy, body={**BODY, "tools": [t]})[0]
                    for t in (dict(tool, strict=False), tool)]

        self.assertEqual(status, 400)
        self.assertIn("no price for strict tool use", text)
        self.assertEqual(statuses, [200, 200])

    def test_the_betas_a_trimmed_claude_cli_sends_are_passed_on(self):
        # Captured from the real claude CLI (2026-11-08) started with
        # CLAUDE_CODE_DISABLE_EXPERIMENTAL_BETAS=1, against a loopback
        # server that refused every request.
        proxy = self.start()
        betas = ("interleaved-thinking-2025-05-14,claude-code-20250219,"
                 "effort-2025-11-24")
        body = {**BODY, "thinking": {"type": "adaptive"},
                "output_config": {"effort": "medium"}}

        status, _ = self.post(proxy, body=body,
                              headers={"anthropic-beta": betas})

        self.assertEqual(status, 200)
        self.assertEqual(self.upstream.requests[0][2]["anthropic-beta"],
                         betas)

    def test_a_beta_token_is_matched_whole_and_by_case(self):
        # Exact tokens only: a pair joined by a space, an allowed token with
        # something before or after it, and a different case are each one
        # unlisted token, so a substring or prefix test would pass them.
        proxy = self.start()
        for beta in ("interleaved-thinking-2025-05-14 effort-2025-11-24",
                     "interleaved-thinking-2025-05-14-x",
                     "x-interleaved-thinking-2025-05-14",
                     "Claude-Code-20250219", "effort-2025-11-24;x"):
            with self.subTest(beta=beta):
                status, text = self.post(proxy, headers={
                    "anthropic-beta": beta})

                self.assertEqual(status, 400)
                self.assertIn("no price for the beta", text)
        self.assertEqual(self.upstream.requests, [])

    def test_a_repeated_beta_header_forwards_only_what_was_checked(self):
        # The proxy passes one anthropic-beta line up; the line it checks
        # must be that line, whichever order a client sends them in.
        proxy = self.start()
        allowed, unlisted = "effort-2025-11-24", "context-1m-2025-08-07"
        for lines in ((allowed, unlisted), (unlisted, allowed)):
            with self.subTest(lines=lines):
                self.upstream.requests.clear()
                conn = http.client.HTTPConnection("127.0.0.1", proxy.port)
                conn.putrequest("POST", "/v1/messages?beta=true")
                conn.putheader("content-type", "application/json")
                conn.putheader("x-api-key", proxy.token)
                for line in lines:
                    conn.putheader("anthropic-beta", line)
                data = json.dumps(BODY).encode()
                conn.putheader("content-length", str(len(data)))
                conn.endheaders(data)
                reply = conn.getresponse()
                reply.read()
                conn.close()

                for _, _, headers, _ in self.upstream.requests:
                    self.assertEqual(headers["anthropic-beta"], allowed)
                self.assertEqual(
                    len(self.upstream.requests),
                    1 if reply.status == 200 else 0)
                self.assertIn(reply.status, (200, 400))

    def test_the_betas_of_an_untrimmed_claude_cli_are_refused(self):
        # The full set the CLI sends without the variable: its extra
        # tokens are pre-release features with no price read.
        proxy = self.start()
        for extra in ("context-management-2025-06-27",
                      "per-turn-control-2026-07-01",
                      "mid-conversation-tool-changes-2026-07-01",
                      "inline-tools-2026-09-15", "advisor-tool-2026-03-01",
                      "advanced-tool-use-2025-11-20",
                      "thinking-token-count-2026-05-13"):
            with self.subTest(extra=extra):
                status, text = self.post(proxy, headers={
                    "anthropic-beta": "interleaved-thinking-2025-05-14,"
                    + extra})

                self.assertEqual(status, 400)
                self.assertIn("no price for the beta " + extra, text)
        self.assertEqual(self.upstream.requests, [])

    def test_a_request_for_a_non_standard_tier_or_beta_is_refused(self):
        proxy = self.start()
        cases = (
            ({**BODY, "service_tier": "priority"}, {}),
            ({**BODY, "inference_geo": "us"}, {}),
            ({**BODY, "inference_geo": "global"}, {}),
            ({**BODY, "speed": "fast"}, {}),
            (BODY, {"anthropic-beta": "fast-mode-2026-02-01"}),
            (BODY, {"anthropic-beta": "some-new-beta-2026-10-01"}),
        )
        for body, headers in cases:
            status, text = self.post(proxy, body=body, headers=headers)
            self.assertEqual(status, 400, (body, headers))
            self.assertIn("price", text)
        self.assertEqual(self.upstream.requests, [])

    def test_every_request_goes_up_as_standard_only(self):
        # The API's default when service_tier is absent is "auto", which
        # may use priority capacity.
        proxy = self.start()

        for tier in (None, "auto", "standard_only"):
            body = dict(BODY) if tier is None else {**BODY,
                                                    "service_tier": tier}
            status, _ = self.post(proxy, body=body)
            self.assertEqual(status, 200, tier)
            sent = json.loads(self.upstream.requests[-1][3])
            self.assertEqual(sent["service_tier"], "standard_only", tier)

    def test_count_tokens_goes_up_unchanged(self):
        self.upstream.body = '{"input_tokens": 12}'
        self.upstream.content_type = "application/json"
        proxy = self.start()

        self.post(proxy, path="/v1/messages/count_tokens")

        self.assertNotIn("service_tier",
                         json.loads(self.upstream.requests[0][3]))

    def test_a_source_the_body_does_not_hold_is_refused(self):
        # The bound of a token per body byte holds only for what the body
        # carries: a url or file source is fetched and priced whole.
        url = {"type": "url", "url": "https://example.com/big.pdf"}
        cases = (
            [{"type": "image", "source": url}],
            [{"type": "document", "source": url}],
            [{"type": "document",
              "source": {"type": "file", "file_id": "file_1"}}],
            [{"type": "image", "source": {"type": "file",
                                          "file_id": "file_1"}}],
            [{"type": "image", "source": {"type": "text", "data": "x"}}],
            [{"type": "image", "source": {"type": "new_kind"}}],
            [{"type": "tool_result", "tool_use_id": "t",
              "content": [{"type": "image", "source": url}]}],
            [{"type": "document", "source": {
                "type": "content",
                "content": [{"type": "image", "source": url}]}}],
        )
        proxy = self.start()
        for content in cases:
            body = {**BODY, "messages": [{"role": "user",
                                          "content": content}]}
            status, text = self.post(proxy, body=body)
            self.assertEqual(status, 400, content)
            self.assertIn("price", text)
        status, text = self.post(proxy, body={
            **BODY, "system": [{"type": "document", "source": url}]})
        self.assertEqual(status, 400)
        self.assertEqual(self.upstream.requests, [])

    def test_a_deeply_nested_source_is_still_refused(self):
        # Twice as deep as the recursion limit lets a recursive walk go.
        # json's C scanner keeps its own bound, and on the Python
        # MODULE.bazel pins (3.12) it parses this depth: if it did not, the
        # refusal would be "request names no model", and this would fail.
        url = {"type": "url", "url": "https://example.com/big.pdf"}
        content = [{"type": "image", "source": url}]
        for _ in range(2 * sys.getrecursionlimit()):
            content = [content]
        proxy = self.start()

        status, text = self.post(proxy, body={
            **BODY, "messages": [{"role": "user", "content": content}]})

        self.assertEqual(status, 400)
        self.assertIn("price", text)
        self.assertEqual(self.upstream.requests, [])

    def test_a_body_too_deep_to_parse_is_400(self):
        data = "[" * 100_000 + "]" * 100_000
        proxy = self.start()
        line = self.raw(proxy, ("POST /v1/messages HTTP/1.1\r\nx-api-key: %s"
                                "\r\nContent-Length: %d\r\n\r\n%s"
                                % (proxy.token, len(data), data)).encode())

        self.assertIn(" 400 ", line)

    def test_a_source_the_body_holds_goes_through(self):
        cases = (
            [{"type": "image", "source": {
                "type": "base64", "media_type": "image/png", "data": "AA=="}}],
            [{"type": "document", "source": {
                "type": "text", "media_type": "text/plain", "data": "x"}}],
            [{"type": "document", "source": {
                "type": "content",
                "content": [{"type": "text", "text": "x"}]}}],
            # A tool's input is the model's own JSON, sent back as text.
            [{"type": "tool_use", "id": "t", "name": "n",
              "input": {"source": {"type": "url"}}}],
        )
        proxy = self.start()
        for content in cases:
            body = {**BODY, "messages": [{"role": "user",
                                          "content": content}]}
            status, _ = self.post(proxy, body=body)
            self.assertEqual(status, 200, content)

    def test_standard_usage_fields_are_priced(self):
        usage = {"input_tokens": 1, "output_tokens": 60,
                 "cache_creation_input_tokens": 5,
                 "cache_read_input_tokens": 0,
                 "cache_creation": {"ephemeral_5m_input_tokens": 5,
                                    "ephemeral_1h_input_tokens": 0},
                 "output_tokens_details": {"thinking_tokens": 50},
                 "server_tool_use": {"web_search_requests": 0,
                                     "web_fetch_requests": 0,
                                     "code_execution_requests": 0},
                 "service_tier": "standard", "inference_geo": "global",
                 "speed": "standard"}
        self.assertFalse(api_proxy.unpriced_usage(usage))
        for key in ("service_tier", "inference_geo", "speed"):
            self.assertFalse(api_proxy.unpriced_usage({key: None}), key)

    def test_non_standard_usage_fields_are_unpriced(self):
        for extra in ({"service_tier": "priority"},
                      {"service_tier": "batch"},
                      {"inference_geo": "us"},
                      {"speed": "fast"},
                      {"some_new_field": "on"},
                      {"some_new_list": [1]},
                      {"cache_creation": {"ephemeral_1h_input_tokens": 3}},
                      {"server_tool_use": {"web_fetch_requests": 1}},
                      {"output_tokens_details": {"other_tokens": 2}}):
            usage = {"input_tokens": 1, "output_tokens": 1, **extra}
            self.assertTrue(api_proxy.unpriced_usage(usage), extra)

    def test_a_reply_with_an_unpriced_usage_key_poisons_the_proxy(self):
        self.upstream.content_type = "application/json"
        self.upstream.body = json.dumps({"usage": {
            "input_tokens": 1, "output_tokens": 1,
            "server_tool_use": {"web_search_requests": 3}}})
        proxy = self.start()

        self.post(proxy)
        status, _ = self.post(proxy)

        self.assertEqual(status, 503)
        self.assertEqual(len(self.upstream.requests), 1)


class ReserveTest(ProxyCase):

    def hold_upstream(self):
        """Makes the first request at the upstream wait, with no timeout,
        until the returned `release` is set; `started` is set once it has
        arrived. Later requests pass, so one admitted by mistake fails the
        test instead of hanging it."""
        started, release = threading.Event(), threading.Event()
        inner = self.upstream

        class Held:
            requests = inner.requests

            def __call__(self, *args):
                if not started.is_set():
                    started.set()
                    release.wait()
                return inner(*args)
        self.upstream = Held()
        return started, release

    def test_a_request_without_max_tokens_is_refused(self):
        proxy = self.start()
        for bad in (None, 0, -1, "10", True, 1.5):
            body = {"model": "claude-opus-5-5", "messages": []}
            if bad is not None:
                body["max_tokens"] = bad
            status, text = self.post(proxy, body=body)
            self.assertEqual(status, 400, bad)
            self.assertIn("max_tokens", text)
        self.assertEqual(self.upstream.requests, [])

    def test_a_request_naming_more_output_than_the_ceiling_is_refused(self):
        # largest_reserve_micro, which a launch on the route is admitted by
        # (api_route.refusal), bounds a request's reservation only if no
        # request names more output than MAX_OUTPUT_TOKENS.
        proxy = self.start()
        status, text = self.post(proxy, body=dict(
            BODY, max_tokens=api_proxy.MAX_OUTPUT_TOKENS + 1))
        self.assertEqual(status, 400)
        self.assertIn("max_tokens", text)
        self.assertIn(str(api_proxy.MAX_OUTPUT_TOKENS), text)
        self.assertEqual(self.upstream.requests, [])

    def test_the_largest_reserve_is_the_two_ceilings_at_top_prices(self):
        price = {"input": 4.0, "output": 20.0, "cache_write": 5.0,
                 "cache_read": 0.20}
        self.assertEqual(128_000, api_proxy.MAX_OUTPUT_TOKENS)
        self.assertEqual(
            api_proxy.reserve_micro(price, api_proxy.MAX_PROMPT_TOKENS,
                                    api_proxy.MAX_OUTPUT_TOKENS),
            api_proxy.largest_reserve_micro(price))
        self.assertEqual(7_560_000, api_proxy.largest_reserve_micro(price))

    def test_the_reserve_is_max_tokens_and_body_bytes_at_top_prices(self):
        haiku = {"input": 0.10, "output": 0.50, "cache_write": 0.125,
                 "cache_read": 0.01, "long_over_tokens": 100000,
                 "long": {"input": 0.50, "output": 2.50, "cache_write": 0.625,
                          "cache_read": 0.05}}
        # The long tier's output (2.50) and cache write (0.625) are the top.
        self.assertEqual(api_proxy.reserve_micro(haiku, 1000, 4000),
                         4000 * 2.50 + 1000 * 0.625)
        self.assertEqual(api_proxy.reserve_micro(PRICES["claude-opus-5-5"],
                                                 3, 1), 50 + 38)

    def test_in_flight_requests_reserve_their_maximum(self):
        started, release = self.hold_upstream()
        # Room for one reserve, not two.
        proxy = self.start(ceiling=RESERVE * 1.5)
        first = threading.Thread(target=self.post, args=(proxy,))
        first.start()
        started.wait()

        status, text = self.post(proxy)
        release.set()
        first.join()

        self.assertEqual(status, 403)
        self.assertIn("exhausted", text)
        self.assertEqual(len(self.upstream.requests), 1)

    def test_a_run_over_its_limit_is_refused_with_credit_left(self):
        started, release = self.hold_upstream()
        limit = round(RESERVE * 1.5 * 1e6)
        with mock.patch.object(api_credit, "RUN_MAX_MICRO", limit):
            proxy = self.start(ceiling=100.0)
            other = self.start(ceiling=100.0, run="run-2")
            first = threading.Thread(target=self.post, args=(proxy,))
            first.start()
            started.wait()

            status, text = self.post(proxy)
            other_status, _ = self.post(other)
            release.set()
            first.join()

        self.assertEqual(status, 403)
        self.assertIn("run limit", text)
        self.assertEqual(other_status, 200)

    def test_a_cost_settled_with_the_clock_behind_the_reading_is_counted(
            self):
        # Opus high r10: the cost row is dated by the clock at the end of
        # the request, and a clock stepped back since the reading dates it
        # before it, where no count sees it.
        reading = NOW + datetime.timedelta(hours=1)
        self.set_credit(100.0, read_at=reading)
        clock = [reading + datetime.timedelta(minutes=10)]
        started, release = self.hold_upstream()
        proxy = self.start(now=lambda: clock[0])
        poster = threading.Thread(target=self.post, args=(proxy,))
        poster.start()
        started.wait()
        clock[0] = reading - datetime.timedelta(minutes=10)
        release.set()
        poster.join()

        later = reading + datetime.timedelta(minutes=20)
        costs, _, _ = api_credit.read_rows(self.ledger)
        self.assertEqual(len(costs), 1)
        self.assertIsNone(api_credit.poisoned(self.ledger))
        self.assertEqual(
            api_credit.remaining_micro(self.ledger, later),
            api_credit.reading(self.ledger)[0] - round(costs[0][1] * 1e6))

    def test_a_clock_refusal_says_what_it_is(self):
        self.set_credit(100.0, read_at=NOW + datetime.timedelta(hours=1))
        proxy = self.start(ceiling=None)

        _, text = self.post(proxy)

        self.assertIn("clock", text)

    def test_a_clock_behind_the_reading_is_refused(self):
        self.set_credit(100.0, read_at=NOW + datetime.timedelta(hours=1))
        proxy = self.start(ceiling=None)

        status, text = self.post(proxy)

        self.assertEqual(status, 503, text)
        self.assertEqual(self.upstream.requests, [])

    def test_an_unmeasured_settle_time_refuses_a_request(self):
        proxy = self.start(ceiling=100.0)
        with mock.patch.object(api_credit, "LAG_SETTLE_MEASURED", None):
            status, text = self.post(proxy)

        self.assertEqual(status, 403)
        self.assertIn("LAG_SETTLE_SECONDS", text)
        self.assertIn("remove", text)
        self.assertEqual(self.upstream.requests, [])

    def test_a_reason_the_proxy_does_not_know_still_refuses(self):
        proxy = self.start(ceiling=100.0)
        with mock.patch.object(api_credit, "admissible",
                               return_value="something new"):
            status, text = self.post(proxy)

        self.assertEqual(status, 403)
        self.assertIn("something new", text)
        self.assertEqual(self.upstream.requests, [])

    def test_no_refusal_reason_falls_through_to_an_admission(self):
        # The reasons admissible gives, and reasons it might give one day
        # (an empty one, a falsy one, another case): all refuse, except
        # None, which is the admission.
        proxy = self.start(ceiling=100.0)

        def admitted(reason):
            with mock.patch.object(api_credit, "admissible",
                                   return_value=reason):
                status, _ = self.post(proxy)
            return status == 200

        known = ("unmeasured", "unread", "credit", None)
        gate_adversary.assert_reasons_handled(
            self, admitted, known[:3], known)

    def test_the_measuring_marker_admits_the_measurement_run(self):
        proxy = self.start(ceiling=100.0)
        with open(self.ledger + api_credit.MEASURING_SUFFIX, "w",
                  encoding="utf-8"):
            pass
        with mock.patch.object(api_credit, "LAG_SETTLE_MEASURED", None):
            status, _ = self.post(proxy)

        self.assertEqual(status, 200)

    def test_runs_together_are_held_to_the_unread_limit(self):
        # Each run is under its own limit; together they have spent more
        # since the latest reading than the margin was derived for.
        started, release = self.hold_upstream()
        limit = round(RESERVE * 1.5 * 1e6)
        with mock.patch.object(api_credit, "UNREAD_MAX_MICRO", limit):
            one = self.start(ceiling=100.0, run="run-1")
            other = self.start(ceiling=100.0, run="run-2")
            first = threading.Thread(target=self.post, args=(one,))
            first.start()
            started.wait()

            status, text = self.post(other)
            release.set()
            first.join()

        self.assertEqual(status, 403)
        self.assertIn("unread limit", text)
        self.assertIn("orphan", text)
        self.assertIn(api_credit.HAND_READ, text)
        self.assertIn("future", text)

    def test_costs_since_the_reading_count_toward_the_unread_limit(self):
        limit = round(RESERVE * 1.5 * 1e6)
        api_credit.record(self.ledger, NOW, "claude-opus-5-5",
                          limit / 1e6 - RESERVE / 2, "other-run")
        with mock.patch.object(api_credit, "UNREAD_MAX_MICRO", limit):
            proxy = self.start(ceiling=100.0)

            status, text = self.post(proxy)

        self.assertEqual(status, 403)
        self.assertIn("unread limit", text)

    def test_a_newer_reading_starts_the_unread_count_again(self):
        limit = round(RESERVE * 1.5 * 1e6)
        api_credit.record(self.ledger, NOW, "claude-opus-5-5",
                          limit / 1e6 - RESERVE / 2, "other-run")
        with mock.patch.object(api_credit, "UNREAD_MAX_MICRO", limit):
            later = NOW + datetime.timedelta(
                seconds=api_credit.LAG_SETTLE_SECONDS + 1)
            proxy = self.start(ceiling=100.0, now=later)
            # The Console shows the cost: a confirmed reading.
            self.set_credit(100.0 - limit / 1e6 + RESERVE / 2,
                            read_at=later)

            status, _ = self.post(proxy)

        self.assertEqual(status, 200)

    def test_another_runs_request_in_flight_is_reserved_too(self):
        started, release = self.hold_upstream()
        one = self.start(ceiling=RESERVE * 1.5, run="run-1")
        other = self.start(ceiling=RESERVE * 1.5, run="run-2")
        first = threading.Thread(target=self.post, args=(one,))
        first.start()
        started.wait()

        status, text = self.post(other)
        release.set()
        first.join()

        self.assertEqual(status, 403)
        self.assertIn("exhausted", text)

    def test_the_reserve_is_settled_by_the_cost_when_the_reply_ends(self):
        proxy = self.start(ceiling=RESERVE * 1.5)

        for _ in range(3):
            status, _ = self.post(proxy)
            self.assertEqual(status, 200)
        self.assertAlmostEqual(self.spent(), 3 * SSE_COST)

    def test_a_refused_upstream_releases_the_reserve(self):
        self.upstream.raises = ConnectionRefusedError("down")
        proxy = self.start()

        self.post(proxy)

        self.assertEqual(self.spent(), 0.0)

    def test_a_lost_upstream_reply_charges_the_reserve(self):
        # The request went whole; the upstream may have billed it.
        self.upstream.raises = api_proxy.UpstreamLost("reset")
        proxy = self.start()

        first, _ = self.post(proxy)
        self.assertAlmostEqual(self.spent(), RESERVE)
        self.upstream.raises = None
        second, _ = self.post(proxy)

        self.assertEqual((first, second), (502, 200))

    def test_a_reply_charged_at_its_reserve_is_marked_a_bound(self):
        self.upstream.raises = api_proxy.UpstreamLost("reset")
        proxy = self.start()

        self.post(proxy)
        self.upstream.raises = None
        self.post(proxy)

        with open(self.ledger, encoding="utf-8") as f:
            costs = [json.loads(line) for line in f if "cost_usd" in line]
        self.assertEqual([bool(row.get("bound")) for row in costs],
                         [True, False])

    TOOLS = {**BODY, "tools": [{"name": "x", "description": "d",
                                "input_schema": {"type": "object"}}]}
    PDF = {**BODY, "messages": [{"role": "user", "content": [{
        "type": "document", "source": {
            "type": "base64", "media_type": "application/pdf",
            "data": "AA=="}}]}]}

    IMAGE = {**BODY, "messages": [{"role": "user", "content": [{
        "type": "image", "source": {
            "type": "base64", "media_type": "image/png", "data": "AA=="}}]}]}

    def assert_lost_usage_charges_the_reserve(self, body, overhead):
        """A reply whose usage was never seen: charged the reserve, which
        bounds even what the body's bytes do not, and the proxy goes on."""
        proxy = self.start()

        self.post_cut(proxy, body=body)
        self.assertAlmostEqual(self.spent(), reserve_of(body, overhead))
        self.upstream.raises = self.upstream.fail = None
        self.upstream.body = SSE
        status, _ = self.post(proxy)

        self.assertEqual(status, 200)

    def test_a_lost_reply_to_a_request_with_tools_charges_more(self):
        self.upstream.raises = api_proxy.UpstreamLost("reset")

        self.assert_lost_usage_charges_the_reserve(self.TOOLS, 804)

    def test_a_lost_reply_to_a_request_with_a_pdf_charges_more(self):
        self.upstream.raises = api_proxy.UpstreamLost("reset")

        self.assert_lost_usage_charges_the_reserve(self.PDF, 1_000_000)

    def test_a_lost_reply_to_a_request_with_an_image_charges_more(self):
        self.upstream.raises = api_proxy.UpstreamLost("reset")

        # The image's 4 bytes of data count as the image, not as text.
        self.assert_lost_usage_charges_the_reserve(self.IMAGE, 4784 - 4)

    def test_a_stream_cut_before_its_usage_with_tools_charges_more(self):
        self.upstream.body = ""
        self.upstream.fail = http.client.IncompleteRead(b"")

        self.assert_lost_usage_charges_the_reserve(self.TOOLS, 804)

    # Thinking sent back: the server rebuilds it from the signature, so
    # its tokens are in no byte of the body.
    THINKING = {**BODY, "messages": [
        {"role": "user", "content": "hi"},
        {"role": "assistant", "content": [
            {"type": "thinking", "thinking": "", "signature": "c2ln"},
            {"type": "text", "text": "x"}]},
        {"role": "user", "content": "go"}]}

    @staticmethod
    def started(usage):
        """A stream cut after its message_start, which carries `usage`."""
        return ('event: message_start\ndata: ' + json.dumps({
            "type": "message_start", "message": {
                "model": "claude-opus-5-5", "usage": usage}}) + '\n\n')

    def lose(self, how):
        """Makes the upstream lose its reply `how`: "reset" after the
        request went, "cut" before any event, or a stream to cut after."""
        if how == "reset":
            self.upstream.raises = api_proxy.UpstreamLost("reset")
        else:
            self.upstream.body = "" if how == "cut" else how
            self.upstream.fail = http.client.IncompleteRead(b"")

    def assert_lost(self, body, how, overhead):
        """A reply lost `how` is charged the reserve of `body` with
        `overhead` (reserve_of), poisons nothing, and the proxy goes on."""
        self.lose(how)
        proxy = self.start()

        self.post_cut(proxy, body=body)
        self.assertAlmostEqual(self.spent(), reserve_of(body, overhead))
        self.upstream.raises = self.upstream.fail = None
        self.upstream.body = SSE
        status, _ = self.post(proxy)

        self.assertIsNone(api_credit.poisoned(self.ledger))
        self.assertEqual(status, 200)

    def test_a_lost_reply_to_thinking_is_charged_the_cap(self):
        # Its prompt's tokens are in no byte, so its reserve is the
        # 1,000,000-token cap, whatever was or was not seen of its usage.
        redacted = {**self.THINKING, "messages": [
            {"role": "assistant", "content": [
                {"type": "redacted_thinking", "data": "c2ln"}]},
            {"role": "user", "content": "go"}]}
        no_input = self.started({"output_tokens": 1})
        null_input = self.started({"input_tokens": None, "output_tokens": 1})
        seen = self.started({"input_tokens": 10, "output_tokens": 1})
        # A malformed message_start, then a whole message_delta.
        malformed_start = self.started(
            {"input_tokens": 10, "cache_read_input_tokens": "x",
             "output_tokens": 1}) + (
            'event: message_delta\ndata: {"type":"message_delta",'
            '"usage":{"output_tokens":5}}\n\n')
        for body, how in ((self.THINKING, "reset"), (self.THINKING, "cut"),
                          (redacted, "reset"), (self.THINKING, no_input),
                          (self.THINKING, null_input), (self.THINKING, seen),
                          (self.THINKING, malformed_start)):
            with self.subTest(how=how, body=body):
                self.setUp()

                self.assert_lost(body, how, 1_000_000)

    def test_a_lost_reply_without_thinking_is_charged_its_reserve(self):
        in_tool_input = {**BODY, "messages": [{"role": "assistant", "content": [
            {"type": "tool_use", "id": "t", "name": "n",
             "input": {"type": "thinking", "signature": "c2ln"}}]}]}
        for body in (BODY, in_tool_input):
            for how in ("reset", "cut"):
                with self.subTest(how=how, body=body):
                    self.setUp()

                    self.assert_lost(body, how, 0)

    def test_thinking_is_refused_where_the_cap_passes_the_ceiling(self):
        # The cap is 10,000 output tokens at 50 and 1,000,000 prompt tokens
        # at 12.5, per million: $13.
        proxy = self.start(ceiling=5.0)

        thinking, _ = self.post(proxy, body=self.THINKING)
        plain, _ = self.post(proxy)

        self.assertEqual((thinking, plain), (403, 200))

    def test_a_prompt_seen_over_the_reserve_poisons_as_over_reserve(self):
        # 100,000 prompt tokens at 10, and 10,000 output tokens at 50, per
        # million: $1.50, more than a reserve of a hundred-odd bytes; the
        # bytes did not bound the prompt.
        self.lose(self.started({"input_tokens": 100_000, "output_tokens": 1}))
        proxy = self.start()

        self.post_cut(proxy)

        self.assertAlmostEqual(self.spent(), 1.5)
        self.assertEqual(api_credit.poisoned(self.ledger),
                         api_proxy.OVER_RESERVE)

    def test_a_prompt_seen_only_in_a_malformed_usage_is_not_seen(self):
        # message_start's cache reads are malformed, so its 10,000 input
        # tokens ($0.10) are no whole prompt, even after a whole
        # message_delta, with the cumulative input_tokens or without: the
        # reply is charged its reserve, not that prompt with max_tokens of
        # output ($0.60), over it.
        for delta in ('{"output_tokens":5}',
                      '{"input_tokens":10000,"output_tokens":5}'):
            with self.subTest(delta=delta):
                self.setUp()

                self.assert_lost(BODY, self.started(
                    {"input_tokens": 10_000, "cache_read_input_tokens": "x",
                     "output_tokens": 1}) + (
                    'event: message_delta\ndata: {"type":"message_delta",'
                    '"usage":' + delta + '}\n\n'), 0)

    def test_a_malformed_usage_lowers_no_count_the_bound_uses(self):
        # message_start, whole, gives the prompt: 10 input tokens and
        # 900,000 cache reads ($0.90). A malformed message_delta's 0 cache
        # reads is no reason to think them fewer: the reply is charged that
        # prompt with max_tokens of output ($0.50), over the reserve.
        self.lose(self.started(
            {"input_tokens": 10, "cache_read_input_tokens": 900_000,
             "output_tokens": 1}) + (
            'event: message_delta\ndata: {"type":"message_delta","usage":'
            '{"cache_read_input_tokens":0,"output_tokens":"x"}}\n\n'))
        proxy = self.start()

        self.post_cut(proxy)

        self.assertAlmostEqual(self.spent(), 1.4001)
        self.assertEqual(api_credit.poisoned(self.ledger),
                         api_proxy.OVER_RESERVE)

    def test_an_image_counts_its_tokens_not_its_bytes(self):
        # A 300 KB screenshot costs at most 4,784 tokens, not 300,000.
        data = "A" * 300_000

        def image():
            return {"type": "image", "source": {
                "type": "base64", "media_type": "image/png", "data": data}}

        def tool_result(*content):
            return {"type": "tool_result", "tool_use_id": "t",
                    "content": list(content)}

        def document(*content):
            return {"type": "document", "source": {
                "type": "content", "content": list(content)}}
        for content in ([image()], [tool_result(image())],
                        [document(image())],
                        [tool_result(document(image()))],
                        ["not a block", image()]):
            body = {**BODY, "messages": [{"role": "user",
                                          "content": content}]}
            size = len(json.dumps(body).encode())
            with self.subTest(content=json.dumps(content)[:60]):
                self.assertEqual(api_proxy.prompt_tokens(body, size),
                                 size - len(data) + 4784)

    def test_an_image_outside_a_content_list_counts_its_bytes_too(self):
        # In a tool's schema it is text the model reads: its bytes count,
        # and so does the image it might be.
        data = "A" * 300_000
        image = {"type": "image", "source": {"type": "base64",
                                             "data": data}}
        body = {**BODY, "tools": [{"name": "x", "input_schema": {
            "type": "object", "examples": [image]}}]}
        size = len(json.dumps(body).encode())

        self.assertEqual(api_proxy.prompt_tokens(body, size),
                         size + 804 + 4784)

    def test_a_malformed_message_list_takes_no_bytes_off(self):
        # The API refuses these; until it does, every byte counts.
        not_data = {"type": "image", "source": {"type": "base64",
                                                "data": 5}}
        # Data that is no string is still an image to the walk that adds.
        for messages, image in (("x", 0), (["x"], 0),
                                ([{"content": [not_data]}], 4784)):
            with self.subTest(messages=messages):
                self.assertEqual(api_proxy.prompt_tokens(
                    {**BODY, "messages": messages}, 10_000), 10_000 + image)

    def test_the_prompt_bound_adds_what_the_bytes_do_not_bound(self):
        def blocks(*content):
            return {**BODY, "messages": [{"role": "user",
                                          "content": list(content)}]}
        image = self.IMAGE["messages"][0]["content"][0]
        custom = {"name": "x", "input_schema": {"type": "object"}}
        cases = (
            (BODY, 0),
            (self.THINKING, 1_000_000),
            # Each image's 4 bytes of data ("AA==") count as the image.
            (self.IMAGE, 4784 - 4),
            (blocks(image, image), 2 * (4784 - 4)),
            # 600 PDF pages of 3,000 text tokens and a 4,784-token image
            # each pass the 1,000,000 cap.
            (self.PDF, 1_000_000),
            (blocks(*[image] * 700), 1_000_000),
            (self.TOOLS, 804),
            ({**BODY, "tool_choice": {"type": "any"}}, 804),
            ({**BODY, "tools": [custom, {"type": "bash_20250124",
                                         "name": "bash"}]}, 804 + 1000),
            ({**BODY, "tools": [{"type": "text_editor_20250728",
                                 "name": "str_replace_based_edit_tool"}]},
             804 + 1000),
            ({**BODY, "tools": [{"type": "computer_20250124",
                                 "name": "computer"}]}, 804 + 7500),
            ({**BODY, "tools": [{"type": "some_new_toolset",
                                 "name": "y"}]}, 804 + 7500),
            ({**BODY, "tools": [{"type": 5, "name": "y"}]}, 804 + 7500),
            ({**BODY, "tools": [dict(custom, type="custom")]}, 804),
            ({**BODY, "tools": ["not a tool"]}, 804),
            # Counted wherever it is, a tool's schema too: more, never less.
            ({**BODY, "tools": [dict(custom, input_schema=image)]},
             804 + 4784),
            (blocks({"type": "document", "source": {
                "type": "text", "media_type": "text/plain",
                "data": "x"}}), 0),
            # A tool's input names no image: it is the model's own JSON.
            (blocks({"type": "tool_use", "id": "t", "name": "n",
                     "input": {"type": "image", "source": {
                         "type": "base64"}}}), 0),
        )
        for body, overhead in cases:
            with self.subTest(overhead=overhead):
                self.assertEqual(api_proxy.prompt_tokens(body, 10),
                                 min(10 + overhead, 1_000_000))
        self.assertEqual(api_proxy.prompt_tokens(BODY, 2_000_000), 1_000_000)

    def test_a_reservation_that_cannot_be_written_refuses_and_poisons(self):
        proxy = self.start()

        with mock.patch.object(api_credit, "reserve",
                               side_effect=OSError("disk full")):
            first, _ = self.post(proxy)
        second, _ = self.post(proxy)

        self.assertEqual((first, second), (503, 503))
        self.assertEqual(self.upstream.requests, [])

    def synced_before_upstream(self):
        """The paths fsynced before the one request posted goes upstream."""
        # The window and the reading come first, from a Console reading: made
        # here by hand, so no directory has been synced by them and the
        # ledger's own writes must do every sync.
        os.makedirs(os.path.dirname(self.ledger), exist_ok=True)
        with open(self.ledger + api_credit.WINDOW_SUFFIX, "w",
                  encoding="utf-8") as f:
            f.write('{"start": "2026-11-07T01:46:14Z", '
                    '"end": "2026-12-10T00:00:00Z"}\n')
        with open(self.ledger + api_credit.READING_SUFFIX, "w",
                  encoding="utf-8") as f:
            f.write('{"left_micro": 110000000, '
                    '"read_at": "2026-11-07T01:46:14Z"}\n')
        events = []
        inner = self.upstream

        def upstream(*args):
            events.append("upstream")
            return inner(*args)
        self.upstream = upstream
        fsync = os.fsync

        def recording(fd):
            events.append(os.readlink("/proc/self/fd/%d" % fd))
            fsync(fd)
        proxy = self.start()

        with mock.patch.object(api_credit.os, "fsync", recording):
            self.post(proxy)

        return events[:events.index("upstream")]

    def assert_durable_before_the_request(self):
        """The ledger and every directory up to / were synced before the
        request went upstream, whatever made them."""
        before = self.synced_before_upstream()

        path = self.ledger
        while True:
            self.assertIn(path, before)
            if path == "/":
                break
            path = os.path.dirname(path)

    def test_the_reservation_is_durable_before_the_request_goes_up(self):
        self.ledger = os.path.realpath(self.ledger)

        self.assert_durable_before_the_request()

    def test_a_new_ledger_directory_is_durable_before_the_request(self):
        # The first request of all, on a ledger in a directory that only a
        # window (not yet a ledger row) has made, and nobody has synced.
        self.ledger = os.path.join(os.path.realpath(self.dir.name), "new",
                                   "ledger.jsonl")

        self.assert_durable_before_the_request()

    def test_a_directory_another_writer_made_is_durable_too(self):
        # Another writer made the directory and has not synced its parent
        # yet (it failed part way, or is about to): this request does not
        # rely on it.
        made = os.path.join(os.path.realpath(self.dir.name), "made")
        os.mkdir(made)
        self.ledger = os.path.join(made, "ledger.jsonl")

        self.assert_durable_before_the_request()

    def test_a_ledger_a_writer_left_unsynced_is_durable_too(self):
        # A writer created the ledger and died before it synced the
        # directory: the file exists, and its entry may not survive.
        made = os.path.join(os.path.realpath(self.dir.name), "made")
        os.mkdir(made)
        self.ledger = os.path.join(made, "ledger.jsonl")
        open(self.ledger, "x", encoding="utf-8").close()

        self.assert_durable_before_the_request()

    def test_a_reply_that_costs_more_than_its_reserve_poisons(self):
        proxy = self.start()
        small = dict(BODY, max_tokens=1)

        self.post(proxy, body=small)
        status, _ = self.post(proxy)

        self.assertAlmostEqual(self.spent(), SSE_COST)
        self.assertEqual(status, 503)


class FakeConnection:
    """An HTTPSConnection whose request or getresponse raises."""

    def __init__(self, request=None, getresponse=None):
        self.raises = {"request": request, "getresponse": getresponse}
        self.closed = 0

    def request(self, *args, **kwargs):
        if self.raises["request"]:
            raise self.raises["request"]

    def getresponse(self):
        raise self.raises["getresponse"]

    def close(self):
        self.closed += 1


class HttpsUpstreamTest(unittest.TestCase):

    def test_a_reply_lost_after_the_request_went_is_upstream_lost(self):
        conn = FakeConnection(getresponse=http.client.RemoteDisconnected(
            "closed"))
        with mock.patch.object(api_proxy.http.client, "HTTPSConnection",
                               return_value=conn):
            with self.assertRaises(api_proxy.UpstreamLost):
                api_proxy.https_upstream("POST", "/v1/messages", {}, b"{}")
        self.assertEqual(conn.closed, 1)

    def test_a_request_that_did_not_go_is_not_upstream_lost(self):
        conn = FakeConnection(request=ConnectionRefusedError("down"))
        with mock.patch.object(api_proxy.http.client, "HTTPSConnection",
                               return_value=conn):
            with self.assertRaises(OSError) as raised:
                api_proxy.https_upstream("POST", "/v1/messages", {}, b"{}")
        self.assertNotIsInstance(raised.exception, api_proxy.UpstreamLost)


class ClientBoundTest(ProxyCase):

    def test_a_silent_client_is_dropped_by_a_socket_timeout(self):
        # A short timeout so the test is quick; the client waits for the
        # close with no timeout of its own.
        with mock.patch.object(api_proxy.Handler, "timeout", 0.05):
            proxy = self.start()
            with socket.create_connection(("127.0.0.1", proxy.port)) as sock:
                self.assertEqual(sock.recv(100), b"")
        self.assertEqual(self.upstream.requests, [])

    def test_connections_beyond_the_cap_are_dropped(self):
        proxy = self.start()
        proxy.slots = threading.BoundedSemaphore(1)
        proxy.slots.acquire()

        self.assertEqual(self.raw(proxy, b"POST /v1/messages HTTP/1.1\r\n"
                                         b"\r\n"), "")


class LifetimeTest(ProxyCase):

    def test_stop_closes_the_port(self):
        proxy = self.start()
        port = proxy.port

        proxy.stop()

        with self.assertRaises(OSError):
            http.client.HTTPConnection("127.0.0.1", port).request(
                "POST", "/v1/messages")

    def test_a_crashed_serve_loop_says_so_without_its_text(self):
        err = io.StringIO()
        with mock.patch.object(api_proxy.Server, "handle_request",
                               side_effect=RuntimeError(SENTINEL)), \
                contextlib.redirect_stderr(err):
            proxy = self.start()
            socket.create_connection(("127.0.0.1", proxy.port)).close()
            proxy.thread.join()

        self.assertEqual(err.getvalue(),
                         "dcfs-api-proxy: the server stopped serving\n")
        # The listener is closed: a client is refused, not left waiting.
        with self.assertRaises(ConnectionRefusedError):
            socket.create_connection(("127.0.0.1", proxy.port))

    def test_the_serve_loop_waits_with_no_timeout(self):
        waits = []

        class Recording(selectors.DefaultSelector):
            def select(self, timeout=None):
                waits.append(timeout)
                return super().select(timeout)
        with mock.patch.object(selectors, "DefaultSelector", Recording):
            proxy = self.start()
            status, _ = self.post(proxy)
            proxy.stop()

        self.assertEqual(status, 200)
        self.assertTrue(waits)
        self.assertEqual(set(waits), {None})

    def test_a_short_write_to_the_stop_pipe_is_an_error(self):
        proxy = self.start()

        with mock.patch.object(api_proxy.os, "write", return_value=0):
            with self.assertRaises(OSError):
                proxy.stop()


if __name__ == "__main__":
    unittest.main()
