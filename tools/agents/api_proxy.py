# SPDX-License-Identifier: MIT
"""A local forwarder that lets a sandboxed Claude CLI use the Anthropic API
key without ever holding it.

foreman starts one Proxy per API run. The CLI is given
ANTHROPIC_BASE_URL=http://127.0.0.1:PORT and, as its ANTHROPIC_API_KEY, the
run's random token; the real key stays in ~/.config/dcfs/anthropic.key, is
read for each request, and is put on the upstream request only. Nothing else
is passed on (a value in the sandbox's environment would be in bubblewrap's
argv, which every local user can read, and a key file in the sandbox could be
read and printed by the agent).

What it does, and refuses:

- It binds 127.0.0.1 on an ephemeral port. Other local users can reach that
  port, so a request must carry the run's token in x-api-key; any other is
  401 and is not forwarded.
- The upstream host is the constant UPSTREAM_HOST, over TLS with the
  certificate verified. Only POST /v1/messages (with no query or `?beta=true`)
  and POST /v1/messages/count_tokens are forwarded; any other path, or a
  path that names a host, is 404.
- The key file is read per request into a local that goes out of scope with
  the request. A missing or unreadable key is 503, nothing is forwarded or
  charged. The key appears in no log, ledger row or error text.
- The model of a request must have a price in the table, else 400: an
  unknown model is refused, not charged as zero.
- The cost of a reply, from its `usage` block priced by the table, is
  appended to the credit ledger (api_credit.py) with one write. Before a
  request goes upstream the spend since the credit's renewal is read: at or
  past `ceiling_usd`, or with an unreadable ledger, the request is refused
  (403, 503) with a message the CLI shows.
- It lives and dies with the run: start() and stop(); the server thread is a
  daemon and nothing polls.
"""

import hmac
import http.client
import http.server
import json
import os
import secrets
import sys
import threading

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import api_credit  # noqa: E402

UPSTREAM_HOST = "api.anthropic.com"
# Bounds an upstream call that cannot say it is stuck
# (docs/rules/style/no-timers.md); a model turn can take minutes.
UPSTREAM_TIMEOUT_S = 600
MAX_BODY = 32 * 1024 * 1024
CHUNK = 8192
MESSAGES = "/v1/messages"
COUNT_TOKENS = "/v1/messages/count_tokens"
ALLOWED_QUERIES = ("", "beta=true")
# The request headers passed on; everything else, including the client's
# authorization, is dropped.
PASSED_HEADERS = ("content-type", "accept", "anthropic-version",
                  "anthropic-beta", "user-agent")
USAGE_KEYS = ("input_tokens", "output_tokens",
              "cache_creation_input_tokens", "cache_read_input_tokens")


def https_upstream(method, path, headers, body):
    """The real upstream: a verified TLS request to UPSTREAM_HOST. Returns an
    object with `status`, `content_type`, `read(size)` and `close()`."""
    conn = http.client.HTTPSConnection(
        UPSTREAM_HOST, timeout=UPSTREAM_TIMEOUT_S)
    conn.request(method, path, body=body, headers=headers)
    reply = conn.getresponse()

    class Reply:
        status = reply.status
        content_type = reply.getheader("Content-Type", "")

        @staticmethod
        def read(size):
            return reply.read(size)

        @staticmethod
        def close():
            conn.close()
    return Reply


def price_cost(prices, model, usage):
    """Dollars for `usage` on `model` (`prices` holds dollars per million
    tokens: input, output, cache_write, cache_read), or None for a model
    with no price."""
    price = prices.get(model)
    if price is None:
        return None
    return (usage.get("input_tokens", 0) * price["input"]
            + usage.get("output_tokens", 0) * price["output"]
            + usage.get("cache_creation_input_tokens", 0)
            * price["cache_write"]
            + usage.get("cache_read_input_tokens", 0)
            * price["cache_read"]) / 1e6


def merge_usage(total, usage):
    for key in USAGE_KEYS:
        value = (usage or {}).get(key)
        if isinstance(value, int) and not isinstance(value, bool):
            total[key] = value


class UsageReader:
    """Collects the `usage` of a reply as it streams past: a server-sent
    stream (message_start, then message_delta, whose counts are cumulative)
    or one JSON body."""

    def __init__(self, streamed):
        self.streamed = streamed
        self.usage = {}
        self.seen = False
        self.buffer = b""

    def feed(self, chunk):
        self.buffer += chunk
        if not self.streamed:
            return
        *lines, self.buffer = self.buffer.split(b"\n")
        for line in lines:
            self.line(line)

    def line(self, line):
        if not line.startswith(b"data:"):
            return
        try:
            event = json.loads(line[5:])
        except ValueError:
            return
        if not isinstance(event, dict):
            return
        message = event.get("message")
        usage = event.get("usage") or (
            message.get("usage") if isinstance(message, dict) else None)
        if usage:
            merge_usage(self.usage, usage)
            self.seen = True

    def finish(self):
        if self.streamed:
            self.line(self.buffer)
        else:
            try:
                body = json.loads(self.buffer)
            except ValueError:
                return
            if isinstance(body, dict) and body.get("usage"):
                merge_usage(self.usage, body["usage"])
                self.seen = True


class Handler(http.server.BaseHTTPRequestHandler):
    server_version = "dcfs-api-proxy"

    def log_message(self, *args):
        pass

    def fail(self, status, message):
        body = json.dumps({"type": "error", "error": {
            "type": "dcfs_proxy_error", "message": message}}).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)
        self.server.proxy.note("%s %s -> %d" % (
            self.command, self.path.split("?")[0], status))

    def do_POST(self):
        proxy = self.server.proxy
        sent = self.headers.get("x-api-key", "")
        if not hmac.compare_digest(sent.encode(), proxy.token.encode()):
            return self.fail(401, "missing or wrong run token")
        path, _, query = self.path.partition("?")
        if path not in (MESSAGES, COUNT_TOKENS) or \
                query not in ALLOWED_QUERIES:
            return self.fail(404, "path not forwarded")
        try:
            length = int(self.headers.get("Content-Length", ""))
        except ValueError:
            return self.fail(411, "Content-Length required")
        if not 0 <= length <= MAX_BODY:
            return self.fail(413, "body too large")
        body = self.rfile.read(length)
        charged = path == MESSAGES
        model = None
        if charged:
            try:
                model = json.loads(body)["model"]
            except (ValueError, KeyError, TypeError):
                return self.fail(400, "request names no model")
            if model not in proxy.prices:
                return self.fail(
                    400, "no price for model %s: refused" % model)
            try:
                spent = proxy.spent()
            except api_credit.CreditError:
                return self.fail(503, "the credit ledger is unreadable: "
                                      "refused")
            if spent >= proxy.ceiling_usd:
                return self.fail(
                    403, "API credit ceiling reached: $%.2f of $%.2f this "
                         "month" % (spent, proxy.ceiling_usd))
        key = proxy.read_key()
        if key is None:
            return self.fail(503, "the API key cannot be read: refused")
        headers = {name: self.headers[name] for name in PASSED_HEADERS
                   if self.headers.get(name)}
        headers["x-api-key"] = key
        headers["accept-encoding"] = "identity"
        del key
        try:
            reply = proxy.upstream(
                "POST", self.path, headers, body)
        except (OSError, http.client.HTTPException):
            return self.fail(502, "the upstream request failed")
        self.forward(reply, charged, model)

    def forward(self, reply, charged, model):
        proxy = self.server.proxy
        streamed = "event-stream" in reply.content_type
        reader = UsageReader(streamed)
        self.send_response(reply.status)
        self.send_header("Content-Type", reply.content_type or
                         "application/json")
        self.send_header("Connection", "close")
        self.end_headers()
        try:
            while True:
                chunk = reply.read(CHUNK)
                if not chunk:
                    break
                reader.feed(chunk)
                self.wfile.write(chunk)
                self.wfile.flush()
        except OSError:
            pass
        finally:
            reply.close()
        reader.finish()
        self.close_connection = True
        proxy.note("%s %s -> %d" % (
            self.command, self.path.split("?")[0], reply.status))
        if charged and reply.status == 200 and reader.seen:
            cost = price_cost(proxy.prices, model, reader.usage)
            if cost is not None:
                proxy.charge(model, cost)


class Proxy:
    """One run's forwarder."""

    def __init__(self, key_file, ledger, prices, ceiling_usd, upstream,
                 run, log_path, now):
        self.key_file = key_file
        self.ledger = ledger
        self.prices = prices
        self.ceiling_usd = ceiling_usd
        self.upstream = upstream
        self.run = run
        self.log_path = log_path
        self.now = now
        self.token = secrets.token_urlsafe(32)
        self.server = http.server.ThreadingHTTPServer(
            ("127.0.0.1", 0), Handler)
        self.server.daemon_threads = True
        self.server.proxy = self
        self.port = self.server.server_address[1]
        self.thread = None
        self.lock = threading.Lock()

    def read_key(self):
        try:
            with open(self.key_file, encoding="utf-8") as f:
                key = f.read().strip()
        except (OSError, UnicodeDecodeError):
            return None
        return key or None

    def spent(self):
        start, end = api_credit.period(self.now())
        return api_credit.spent(self.ledger, start, end)

    def charge(self, model, cost):
        api_credit.record(self.ledger, self.now(), model, cost, self.run)

    def note(self, line):
        with self.lock:
            with open(self.log_path, "a", encoding="utf-8") as f:
                f.write(line + "\n")

    def start(self):
        self.thread = threading.Thread(
            target=self.server.serve_forever, kwargs={"poll_interval": 0.05},
            daemon=True)
        self.thread.start()

    def stop(self):
        if self.thread is not None:
            self.server.shutdown()
            self.thread.join()
            self.thread = None
        self.server.server_close()
