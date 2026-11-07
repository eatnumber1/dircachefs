# SPDX-License-Identifier: MIT
"""Tests for api_proxy.py: the local forwarder that keeps the Anthropic API
key out of the sandbox. A fake upstream stands in for api.anthropic.com; no
test reaches the network or holds a real key."""

import datetime
import http.client
import json
import os
import tempfile
import threading
import unittest

import api_credit
import api_proxy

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


class FakeUpstream:
    """Records the requests and answers with a scripted reply."""

    def __init__(self, status=200, body=SSE,
                 content_type="text/event-stream"):
        self.status, self.body, self.content_type = status, body, content_type
        self.requests = []

    def __call__(self, method, path, headers, body):
        self.requests.append((method, path, dict(headers), body))
        return FakeReply(self.status, self.body, self.content_type)


class FakeReply:
    def __init__(self, status, body, content_type):
        self.status = status
        self._body = body.encode()
        self.content_type = content_type
        self._pos = 0

    def read(self, size):
        chunk = self._body[self._pos:self._pos + size]
        self._pos += len(chunk)
        return chunk

    def close(self):
        pass


class ProxyCase(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.key = os.path.join(self.dir.name, "anthropic.key")
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")
        self.log = os.path.join(self.dir.name, "proxy.log")
        self.write_key(SENTINEL)
        self.upstream = FakeUpstream()

    def write_key(self, text):
        with open(self.key, "w", encoding="utf-8") as f:
            f.write(text + "\n")
        os.chmod(self.key, 0o600)

    def start(self, ceiling=100.0, prices=PRICES):
        proxy = api_proxy.Proxy(
            key_file=self.key, ledger=self.ledger, prices=prices,
            ceiling_usd=ceiling, upstream=self.upstream, run="run-1",
            log_path=self.log, now=lambda: NOW)
        proxy.start()
        self.addCleanup(proxy.stop)
        return proxy

    def post(self, proxy, path="/v1/messages?beta=true", token=None,
             body=None, headers=None):
        conn = http.client.HTTPConnection("127.0.0.1", proxy.port, timeout=10)
        data = json.dumps(body or {"model": "claude-opus-5-5",
                                   "messages": []})
        send = {"content-type": "application/json",
                "x-api-key": proxy.token if token is None else token}
        send.update(headers or {})
        conn.request("POST", path, body=data, headers=send)
        reply = conn.getresponse()
        text = reply.read().decode()
        conn.close()
        return reply.status, text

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
            ceiling_usd=1.0, upstream=self.upstream, run="r2",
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
            self.assertEqual(len(f.readlines()), 8)
        self.assertAlmostEqual(self.spent(), 8 * SSE_COST)


class CeilingTest(ProxyCase):

    def test_the_next_request_is_refused_at_the_ceiling(self):
        api_credit.record(self.ledger, NOW, "claude-opus-5-5", 5.0, "earlier")
        proxy = self.start(ceiling=5.0)

        status, text = self.post(proxy)

        self.assertEqual(status, 403)
        self.assertIn("ceiling", text)
        self.assertEqual(self.upstream.requests, [])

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


class LifetimeTest(ProxyCase):

    def test_stop_closes_the_port(self):
        proxy = self.start()
        port = proxy.port

        proxy.stop()

        with self.assertRaises(OSError):
            http.client.HTTPConnection("127.0.0.1", port, timeout=2).request(
                "POST", "/v1/messages")


if __name__ == "__main__":
    unittest.main()
