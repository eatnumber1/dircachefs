# SPDX-License-Identifier: MIT
"""A local forwarder that lets a sandboxed Claude CLI use the Anthropic API
key without ever holding it.

foreman starts one Proxy per API run. The CLI is given
ANTHROPIC_BASE_URL=http://127.0.0.1:PORT and, as its ANTHROPIC_API_KEY, the
run's random token (`Proxy.token`). The token reaches the CLI by the
inherited environment of the process foreman starts, never in argv: a value
given to bubblewrap with `--setenv` is in its command line, which every
local user can read (foreman.py will do so when it wires this in). The real
key stays in ~/.config/dcfs/anthropic.key, is read for each request and is
put on the upstream request only; a key file in the sandbox could be read
and printed by the agent.

What it does, and refuses:

- It binds 127.0.0.1 on an ephemeral port. Other local users can reach that
  port, so a request must carry the run's token in x-api-key; any other is
  401 and is not forwarded. A client that goes silent is dropped by a socket
  timeout, and at most MAX_CLIENTS connections are served at once.
- The upstream host is the constant UPSTREAM_HOST, over TLS with the
  certificate verified. Only POST /v1/messages (with no query or `?beta=true`)
  and POST /v1/messages/count_tokens are forwarded; any other path, or a
  path that names a host, is 404. The JSON body is parsed once and the
  parsed form is what goes upstream, so the model that is priced is the model
  that is used.
- The key is read per request into a local and put in the upstream headers,
  which are dropped with the request. It must be only [A-Za-z0-9_-]: any
  other file content is "unreadable" (503), so no header-building error can
  quote it. A missing or unreadable key is 503, nothing is forwarded or
  charged. The key appears in no log, ledger row or error text, and the
  server prints no exception text at all (handle_error).
- The model of a request must have a price in the table, else 400: an
  unknown model is refused, not charged as zero. So is a request for what
  the table does not price: a server tool (web_search, web_fetch,
  code_execution, mcp_servers), the one-hour cache write, the 1M-context
  beta. A reply whose usage still carries a non-zero key the table does not
  cover is charged what the table covers and then poisons the proxy: later
  requests are 503, because the ledger would under-count.
- The cost of a reply, from its `usage` block priced by the table, is
  appended to the credit ledger (api_credit.py) with one write; this proxy
  is the ledger's only writer. If that write fails the proxy is poisoned the
  same way. A client that leaves does not end the charge: the upstream reply
  is still read to its end, with nothing more sent to the client, since its
  usage comes last. A charged reply that ends before its whole usage is
  seen (the upstream breaks off, or a usage is not an object) is charged
  its reserve, or the cost seen if that is more, and poisons the proxy: the
  ledger may count more than was spent, never less. stop() waits for each
  request in flight to be charged.
- The ceiling: a request is admitted only if the spend since the credit's
  renewal, plus the reserves of the requests in flight, plus its own reserve
  (`reserve_usd`, a per-request maximum) is within `ceiling_usd`; else 403.
  The check and the reservation are under one lock, and the reserve is
  settled (replaced by the real cost, written to the ledger) when the reply
  ends. So the spend stays within the ceiling as long as no reply costs more
  than the reserve; one that does exceeds the ceiling by the excess alone. An
  unreadable ledger is 503.
- It lives and dies with the run: start() and stop(). The server thread is a
  daemon. The only timers are named where they are used: the client socket
  timeout, the upstream timeout and serve_forever's poll_interval (the
  stdlib server cannot be woken from its select, so shutdown() waits at most
  one interval).
"""

import hmac
import http.client
import http.server
import json
import os
import re
import secrets
import ssl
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
# A drop of a client that goes silent before it has sent a request: it
# cannot signal, and an unauthenticated local client could hold a thread.
CLIENT_TIMEOUT_S = 60
MAX_CLIENTS = 32
# Per-request maximum cost reserved against the ceiling until the reply ends.
RESERVE_USD = 2.0
KEY_PATTERN = re.compile(r"[A-Za-z0-9_-]+")
# Reply headers passed back: a client that retries needs them.
PASSED_BACK = ("retry-after", "x-should-retry", "request-id")
SERVER_TOOLS = ("web_search", "web_fetch", "code_execution")
# Why a reply poisons the proxy.
UNPRICED = "a reply used what the price table lacks"
UNKNOWN = "a reply ended before its whole usage was seen"
USAGE_KEYS = ("input_tokens", "output_tokens",
              "cache_creation_input_tokens", "cache_read_input_tokens")


def https_upstream(method, path, headers, body):
    """The real upstream: a verified TLS request to UPSTREAM_HOST. Returns an
    object with `status`, `content_type`, `headers`, `read1(size)` and
    `close()`."""
    conn = http.client.HTTPSConnection(
        UPSTREAM_HOST, timeout=UPSTREAM_TIMEOUT_S,
        context=ssl.create_default_context())
    conn.request(method, path, body=body, headers=headers)
    reply = conn.getresponse()

    class Reply:
        status = reply.status
        content_type = reply.getheader("Content-Type", "")
        headers = {name: reply.getheader(name) for name in PASSED_BACK
                   if reply.getheader(name)}

        @staticmethod
        def read1(size):
            # What has arrived, up to `size`, without waiting for more: an
            # SSE event is passed on when it comes (HTTPResponse is an
            # io.BufferedIOBase, whose read1 makes at most one read of the
            # stream; https://docs.python.org/3/library/io.html).
            return reply.read1(size)

        @staticmethod
        def close():
            conn.close()
    return Reply


def price_cost(prices, model, usage):
    """Dollars for `usage` on `model` (`prices` holds dollars per million
    tokens: input, output, cache_write, cache_read), or None for a model
    with no price. A price with a `long` entry (api_prices.py) switches to it
    when the whole prompt is over `long_over_tokens`."""
    price = prices.get(model)
    if price is None:
        return None
    if "long" in price:
        prompt = (usage.get("input_tokens", 0)
                  + usage.get("cache_creation_input_tokens", 0)
                  + usage.get("cache_read_input_tokens", 0))
        if prompt > price["long_over_tokens"]:
            price = price["long"]
    return (usage.get("input_tokens", 0) * price["input"]
            + usage.get("output_tokens", 0) * price["output"]
            + usage.get("cache_creation_input_tokens", 0)
            * price["cache_write"]
            + usage.get("cache_read_input_tokens", 0)
            * price["cache_read"]) / 1e6


def unpriced_request(body, headers):
    """Why the table cannot price this request, or None."""
    if "context-1m" in (headers.get("anthropic-beta") or ""):
        return "the 1M-context beta"
    if "mcp_servers" in body:
        return "mcp_servers"
    for tool in body.get("tools") or ():
        kind = tool.get("type") if isinstance(tool, dict) else None
        if isinstance(kind, str) and kind.startswith(SERVER_TOOLS):
            return "the server tool " + kind

    def one_hour(node):
        if isinstance(node, dict):
            return node.get("ttl") == "1h" or any(
                one_hour(v) for v in node.values())
        if isinstance(node, list):
            return any(one_hour(v) for v in node)
        return False
    if one_hour(body):
        return "the one-hour cache write"
    return None


def unpriced_usage(usage):
    """True if `usage` has a non-zero count the table does not cover."""
    for key, value in usage.items():
        if key in USAGE_KEYS:
            continue
        if key == "cache_creation":
            value = {k: v for k, v in (value or {}).items()
                     if k != "ephemeral_5m_input_tokens"}
        if isinstance(value, dict):
            if unpriced_usage(value):
                return True
        elif isinstance(value, (int, float)) and not isinstance(
                value, bool) and value:
            return True
    return False


def merge_usage(total, usage):
    for key in USAGE_KEYS:
        value = usage.get(key)
        if isinstance(value, int) and not isinstance(value, bool):
            total[key] = value


class UsageReader:
    """Collects the `usage` of a reply as it streams past: a server-sent
    stream (message_start, then message_delta, whose counts are cumulative)
    or one JSON body. `final` is True once the reply's whole usage is known:
    a stream's message_delta usage, or a whole body's usage. A usage that is
    not an object leaves the reply's cost unknown (`malformed`)."""

    def __init__(self, streamed):
        self.streamed = streamed
        self.usage = {}
        self.final = False
        self.malformed = False
        self.unpriced = False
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
        if "usage" in event:
            self.take(event["usage"], final=True)
        elif isinstance(message, dict) and "usage" in message:
            self.take(message["usage"], final=False)

    def take(self, usage, final):
        if not isinstance(usage, dict):
            self.malformed = True
            return
        merge_usage(self.usage, usage)
        self.unpriced = self.unpriced or unpriced_usage(usage)
        self.final = self.final or final

    def finish(self):
        if self.streamed:
            self.line(self.buffer)
            return
        try:
            body = json.loads(self.buffer)
        except ValueError:
            return
        if isinstance(body, dict) and "usage" in body:
            self.take(body["usage"], final=True)


class Handler(http.server.BaseHTTPRequestHandler):
    server_version = "dcfs-api-proxy"
    timeout = CLIENT_TIMEOUT_S

    def log_message(self, *args):
        pass

    def handle(self):
        slots = self.server.proxy.slots
        if not slots.acquire(blocking=False):
            return
        try:
            super().handle()
        finally:
            slots.release()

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
        self.held = 0.0
        try:
            self.post()
        except (OSError, http.client.HTTPException):
            pass
        except Exception:  # pylint: disable=broad-except
            # No text: an exception can quote what it was building.
            try:
                self.fail(500, "internal error")
            except OSError:
                pass
        finally:
            self.server.proxy.release(self.held)

    def post(self):
        """Handles one request; self.held is the reserve it holds."""
        proxy = self.server.proxy
        sent = self.headers.get("x-api-key", "")
        if not hmac.compare_digest(sent.encode(), proxy.token.encode()):
            return self.fail(401, "missing or wrong run token")
        path, _, query = self.path.partition("?")
        if path not in (MESSAGES, COUNT_TOKENS) or \
                query not in ALLOWED_QUERIES:
            return self.fail(404, "path not forwarded")
        length = self.headers.get("Content-Length", "")
        if not (length.isascii() and length.isdigit()):
            return self.fail(411, "Content-Length required")
        if int(length) > MAX_BODY:
            return self.fail(413, "body too large")
        parsed = None
        try:
            parsed = json.loads(self.rfile.read(int(length)))
        except ValueError:
            pass
        charged = path == MESSAGES
        model = parsed.get("model") if isinstance(parsed, dict) else None
        if not isinstance(parsed, dict) or (
                charged and not isinstance(model, str)):
            return self.fail(400, "request names no model")
        if charged:
            if model not in proxy.prices:
                return self.fail(
                    400, "no price for model %s: refused" % model)
            why = unpriced_request(parsed, self.headers)
            if why:
                return self.fail(
                    400, "no price for %s: refused" % why)
            refusal = proxy.admit()
            if refusal:
                return self.fail(*refusal)
        if charged:
            self.held = proxy.reserve_usd
        key = proxy.read_key()
        if key is None:
            return self.fail(503, "the API key cannot be read: refused")
        headers = {name: self.headers[name] for name in PASSED_HEADERS
                   if self.headers.get(name)}
        headers["x-api-key"] = key
        headers["accept-encoding"] = "identity"
        # The headers hold the key until this request ends; it is a local.
        try:
            reply = proxy.upstream(
                "POST", self.path, headers, json.dumps(parsed).encode())
        except (OSError, http.client.HTTPException):
            return self.fail(502, "the upstream request failed")
        self.forward(reply, charged, model)

    def forward(self, reply, charged, model):
        """Streams the reply and charges what its usage showed."""
        proxy = self.server.proxy
        streamed = "event-stream" in reply.content_type
        reader = UsageReader(streamed)
        self.send_response(reply.status)
        self.send_header("Content-Type", reply.content_type or
                         "application/json")
        for name in PASSED_BACK:
            if reply.headers.get(name):
                self.send_header(name, reply.headers[name])
        self.send_header("Connection", "close")
        self.close_connection = True
        # A client that leaves does not stop the charge: the upstream reply
        # is read to its end either way, since its usage comes last.
        client = self.to_client(self.end_headers)
        try:
            while True:
                chunk = reply.read1(CHUNK)
                if not chunk:
                    break
                reader.feed(chunk)
                if client:
                    client = self.to_client(lambda: self.write_chunk(chunk))
        except (OSError, http.client.HTTPException):
            # The upstream broke off; whether its usage was whole is
            # decided below.
            pass
        finally:
            reply.close()
        reader.finish()
        if charged and reply.status == 200:
            seen = price_cost(proxy.prices, model, reader.usage)
            if reader.final and not reader.malformed:
                proxy.settle(model, seen, UNPRICED if reader.unpriced
                             else None)
            else:
                # The usage is unknown: charge what bounds the request and
                # stop, so the ledger never counts less than was spent.
                proxy.settle(model, max(seen, self.held), UNKNOWN)
        proxy.note("%s %s -> %d" % (
            self.command, self.path.split("?")[0], reply.status))

    def write_chunk(self, chunk):
        self.wfile.write(chunk)
        self.wfile.flush()

    @staticmethod
    def to_client(write):
        """Runs `write`; False if the client has gone (an OSError)."""
        try:
            write()
        except OSError:
            return False
        return True


class Server(http.server.ThreadingHTTPServer):
    # server_close() joins every request thread (socketserver docs,
    # ThreadingMixIn: block_on_close, daemon_threads), so stop() returns only
    # once each request in flight has been charged.
    daemon_threads = False
    block_on_close = True

    def handle_error(self, request, client_address):
        """Prints no exception text: it could quote the key."""
        sys.stderr.write("dcfs-api-proxy: a request failed\n")


class Proxy:
    """One run's forwarder."""

    def __init__(self, key_file, ledger, prices, ceiling_usd, upstream,
                 run, log_path, now, reserve_usd=RESERVE_USD):
        self.key_file = key_file
        self.ledger = ledger
        self.prices = prices
        self.ceiling_usd = ceiling_usd
        self.reserve_usd = reserve_usd
        self.upstream = upstream
        self.run = run
        self.log_path = log_path
        self.now = now
        self.token = secrets.token_urlsafe(32)
        self.server = Server(("127.0.0.1", 0), Handler)
        self.server.proxy = self
        self.port = self.server.server_address[1]
        self.thread = None
        self.lock = threading.Lock()
        self.slots = threading.BoundedSemaphore(MAX_CLIENTS)
        self.reserved = 0.0
        self.poisoned = None

    def read_key(self):
        try:
            with open(self.key_file, encoding="utf-8") as f:
                key = f.read().strip()
        except (OSError, UnicodeDecodeError):
            return None
        return key if KEY_PATTERN.fullmatch(key) else None

    def admit(self):
        """Reserves a request's maximum cost, or returns (status, message)
        for the refusal. The check and the reservation are one step."""
        with self.lock:
            if self.poisoned:
                return 503, "the proxy stopped charging: " + self.poisoned
            try:
                start, end = api_credit.period(self.now())
                spent = api_credit.spent(self.ledger, start, end)
            except api_credit.CreditError:
                return 503, "the credit ledger is unreadable: refused"
            if spent + self.reserved + self.reserve_usd > self.ceiling_usd:
                return 403, (
                    "API credit ceiling reached: $%.2f spent and $%.2f "
                    "in flight of $%.2f this month"
                    % (spent, self.reserved, self.ceiling_usd))
            self.reserved += self.reserve_usd
            return None

    def release(self, amount):
        if amount:
            with self.lock:
                self.reserved -= amount

    def settle(self, model, cost, poison=None):
        """Writes a reply's cost to the ledger; a failed write, or a reply
        whose cost the ledger cannot know (`poison`, the reason), stops the
        proxy (503 from then on)."""
        with self.lock:
            try:
                api_credit.record(
                    self.ledger, self.now(), model, cost, self.run)
            except (OSError, api_credit.CreditError):
                self.poisoned = "a ledger write failed"
            if poison and not self.poisoned:
                self.poisoned = poison

    def note(self, line):
        with self.lock:
            try:
                with open(self.log_path, "a", encoding="utf-8") as f:
                    f.write(line + "\n")
            except OSError:
                # The log is a convenience; the ledger is not.
                pass

    def start(self):
        # poll_interval: serve_forever sees shutdown() only when its select
        # wakes, and the stdlib offers no other wake-up; the interval is
        # the bound on stop(), and nothing else depends on it.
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
