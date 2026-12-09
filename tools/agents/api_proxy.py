# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A local forwarder that lets a sandboxed Claude CLI use the Anthropic API
key without ever holding it (plan step F611).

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
  server prints no exception text at all (handle_error, serve).
- The model of a request must have a price in the table, else 400: an unknown
  model is refused, not charged as zero. So is a request for what the table
  does not price: a server tool (web_search, web_fetch, code_execution,
  mcp_servers), the one-hour cache write, a structured output
  (output_config.format, or a tool's strict), an image or document source the
  body does not hold (a url or file: INLINE_SOURCES), any anthropic-beta
  token not in ALLOWED_BETAS (three), and an inference_geo, a speed or a
  service_tier other than "auto" or "standard_only" (STANDARD_REQUEST). Every
  charged request goes up with service_tier "standard_only", since the API's
  default is "auto". A reply whose usage still carries what the table does
  not price (a non-zero count it does not cover, a tier other than the
  standard, a value of an unknown shape: unpriced_usage) is charged what the
  table covers and then poisons the proxy: later requests are 503, because
  the ledger would under-count. Poisoning writes a marker beside the ledger
  (api_credit.poison), so every later run on the ledger refuses too, until a
  human sets the ledger right and deletes it (api_credit.py, "Poisoned").
- The cost of a reply, from its `usage` block priced by the table, is
  appended to the credit ledger (api_credit.py) with one write; this proxy
  is the ledger's only writer. If that write fails the proxy is poisoned the
  same way. A client that leaves does not end the charge: the upstream reply
  is still read to its end, with nothing more sent to the client, since its
  usage comes last. A charged reply that ends before its whole usage is
  seen (an overloaded_error mid-stream, a reset, the upstream timeout, or a
  usage that is malformed) is charged its reserve, or more if the cost seen
  or the prompt seen with max_tokens of output is more. Such a break is
  routine, and the reserve bounds it, so it does not poison the proxy: a
  request that sends thinking back, whose tokens no byte bounds, reserves
  the 1,000,000-token cap (prompt_tokens, sends_thinking), so a reply to it
  that is lost is charged the cap. A poison would stop every proxy on the
  ledger until a human clears it; the cap never under-counts and never
  stops (Main's ruling, 2026-11-07). Only what makes the ledger
  untrustworthy poisons (a ledger write that fails, a reply over its
  reserve, a usage the table does not price).
  stop() waits for each request in flight to be charged.
- The ceiling: a request must name max_tokens, at most MAX_OUTPUT_TOKENS
  (else 400; largest_reserve_micro, which a launch on the route must be
  able to pay, api_route.refusal, counts that many). Its reserve stands
  for the most it can cost (reserve_micro: max_tokens at the model's highest
  output price plus prompt_tokens at its highest prompt price, from
  api_prices.py: a token per body byte, plus what images, PDFs and tools cost
  beyond their bytes). It is admitted only if what is left, the Console's
  latest reading less what the ledger records since it
  (api_credit.remaining_micro), less its reserve, is at least
  api_credit.MARGIN_MICRO, and what the ledger holds since the last
  reading the Console confirmed (api_credit.unread_micro) with this
  reserve is at most api_credit.UNREAD_MAX_MICRO; else 403. What is left counts
  every reservation still open in the ledger, a request in flight in this run
  or in any other that shares the ledger. The check and the reservation are one
  step under the ledger's flock (api_credit.locked), and the request's cost,
  written before its reply ends, settles its reservation. So the spend stays
  within the reading while each reply costs at most its reserve. A reply that
  costs more is charged in full and poisons the proxy; the requests then in
  flight may exceed theirs too, so the reading can be passed by the sum of
  their excesses, over at most MAX_CLIENTS requests per run. An unreadable
  ledger is 503.
- It lives and dies with the run: start() and stop(). The serving thread
  waits in a select with no timeout on the listener and a pipe, which
  stop() writes to; stop() then waits for each request in flight to be
  charged. The only timers are named where they are used: the client
  socket timeout and the upstream timeout.
"""

import copy
import hmac
import http.client
import http.server
import io
import json
import math
import os
import re
import secrets
import selectors
import ssl
import sys
import threading
import types

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import api_credit  # noqa: E402

UPSTREAM_HOST = "api.anthropic.com"
# Bounds an upstream call that cannot say it is stuck
# (docs/rules/style/no-timers.md); a model turn can take minutes. A chosen
# bound on waiting, not a measurement.
UPSTREAM_TIMEOUT_S = 600
# The API's own limit on a request body: "Messages API | 128 MB" and
# "Token Counting API | 128 MB" ("Request size limits",
# https://platform.claude.com/docs/en/api/errors, read 2026-11-07), read
# as the smaller, 128,000,000 bytes; past it the API answers 413 too. A
# body is held in memory and parsed whole, so up to MAX_CLIENTS of them
# can be held at once.
MAX_BODY = 128 * 1000 * 1000
# The most read of the upstream reply, and written to the client, at once:
# the io module's "default buffer size used by the module's buffered I/O
# classes" (https://docs.python.org/3/library/io.html,
# io.DEFAULT_BUFFER_SIZE, read 2026-11-07); read1 returns "up to size"
# bytes, less when less has arrived.
CHUNK = io.DEFAULT_BUFFER_SIZE
MESSAGES = "/v1/messages"
COUNT_TOKENS = "/v1/messages/count_tokens"
ALLOWED_QUERIES = ("", "beta=true")
# The request headers passed on; everything else, including the client's
# authorization, is dropped.
PASSED_HEADERS = ("content-type", "accept", "anthropic-version",
                  "anthropic-beta", "user-agent")
# A drop of a client that goes silent before it has sent a request: it
# cannot signal, and an unauthenticated local client could hold a thread.
# 60 seconds is a chosen bound on that hold, and on how long stop() can
# wait for such a client: a bound on waiting, not a measurement.
CLIENT_TIMEOUT_S = 60
# A bound on the connections served at once: at least the lanes (numbered
# up to 34 on 2026-11-07), a session each (foreman starts one Proxy per
# run, so one proxy has fewer). Each holds two file descriptors (its
# socket and the upstream's): 128, well under RLIMIT_NOFILE (1,048,576
# here). Past the bound a connection is closed with no 503, which needs
# its request read first: a close with the client's data unread can reset
# the reply away (RFC 9112, 9.6 Tear-down). The slot comes before the
# token check, since it bounds the threads waiting on clients: a local
# user without the token can hold every slot for CLIENT_TIMEOUT_S.
MAX_CLIENTS = 64
KEY_PATTERN = re.compile(r"[A-Za-z0-9_-]+")
# Reply headers passed back: a client that retries needs them.
PASSED_BACK = ("retry-after", "x-should-retry", "request-id")
SERVER_TOOLS = ("web_search", "web_fetch", "code_execution")
# The anthropic-beta tokens passed on: the three the claude CLI sends when
# api_route starts it with CLAUDE_CODE_DISABLE_EXPERIMENTAL_BETAS=1 (captured
# 2026-11-08); its other seven are pre-release and stay refused, as does fast
# mode, which is priced above the table. The pricing page lists its modifiers
# (batch, cache, inference_geo, fast mode) and no beta header is one
# (https://platform.claude.com/docs/en/about-claude/pricing, 2026-11-08), but
# no page states the price of claude-code-20250219 or effort-2025-11-24: the
# first real calls compare the Console's drop with the ledger (F633).
ALLOWED_BETAS = ("interleaved-thinking-2025-05-14", "claude-code-20250219",
                 "effort-2025-11-24")
# Request fields that pick a price, and the values let through.
# inference_geo "us" costs 1.1x, speed "fast" costs a premium, and any
# other value is unread, so neither field may be sent. service_tier is
# "auto" when absent, which may use priority capacity, whose price is not
# documented: "auto" and absent are let through and rewritten to
# STANDARD_ONLY, the one value the table prices
# (https://platform.claude.com/docs/en/api/service-tiers and
# https://platform.claude.com/docs/en/about-claude/pricing, read
# 2026-11-07).
STANDARD_ONLY = "standard_only"
STANDARD_REQUEST = {"service_tier": ("auto", STANDARD_ONLY),
                    "inference_geo": (), "speed": ()}
# The content sources a request may name, by block type: those the body
# holds. A url or file source is fetched and priced as input tokens whole
# (https://platform.claude.com/docs/en/api/messages: image sources base64,
# url, file; document sources base64, text, content, url, file; and
# https://platform.claude.com/docs/en/build-with-claude/files: "File
# content used in Messages requests is priced as input tokens"; read
# 2026-11-07), so its cost is not bounded by the body's bytes.
INLINE_SOURCES = {"image": ("base64",),
                  "document": ("base64", "text", "content")}
# The usage strings and the values priced at the table's rates (the same
# pages): service_tier "priority" and "batch" (50% off) and inference_geo
# "us" are not, nor is any other value; null is no tier.
STANDARD_USAGE = {"service_tier": ("standard", None),
                  "inference_geo": ("global", None),
                  "speed": ("standard", None)}
# Counts inside a usage object that a priced key already holds: the
# five-minute cache write is cache_creation_input_tokens, and thinking
# tokens are output_tokens.
COUNTED_ELSEWHERE = {"cache_creation": ("ephemeral_5m_input_tokens",),
                     "output_tokens_details": ("thinking_tokens",)}
# Why a reply poisons the proxy.
UNPRICED = "a reply used what the price table lacks"
OVER_RESERVE = "a reply cost more than its reserve"
USAGE_KEYS = ("input_tokens", "output_tokens",
              "cache_creation_input_tokens", "cache_read_input_tokens")
# The prompt tokens a request's bytes do not bound (prompt_tokens), from
# the docs read 2026-11-07. A base64 image costs ceil(w/28) * ceil(h/28)
# tokens after it is downscaled to its model's limit, and the table of
# limits has two rows: "High-resolution | Claude 4.7 and later models |
# 2,576 px | 4,784" and "Standard | All other models | 1,568 px | 1,568"
# (https://platform.claude.com/docs/en/build-with-claude/vision,
# "Resolution and token cost"). 4,784 is taken for every model. A request
# holds up to 600 images, but no cap on the count is needed: 210 images
# pass MAX_PROMPT_TOKENS.
IMAGE_TOKENS = 4784
# A PDF page "typically uses 1,500-3,000 tokens" of text, a typical figure
# and not a maximum, and each page is also an image, priced as above; a
# PDF has at most 600 pages
# (https://platform.claude.com/docs/en/build-with-claude/pdf-support).
# Its pages' bytes bound nothing, so a document is taken at 600 pages; at
# 3,000 + IMAGE_TOKENS a page that passes MAX_PROMPT_TOKENS, which is the
# bound that holds for it.
PDF_PAGE_TOKENS = 600 * (3000 + IMAGE_TOKENS)
# Tool use adds a system prompt whose tokens depend on the model and on
# tool_choice (auto or none / any or tool): Opus 5.5 286/blank, Opus 5
# 286/406, Sonnet 5.5 286/blank, Sonnet 5 354/474, Haiku 5.5 286/406; the
# most the table lists is 804, Opus 4.7's any/tool
# (https://platform.claude.com/docs/en/about-claude/pricing, "Tool use
# pricing"; the same on
# https://platform.claude.com/docs/en/agents-and-tools/tool-use/overview).
# The Fable and Mythos models have no row, and two any/tool cells are
# blank: for those, 804 is assumed, not read. It is taken for every model
# and either tool_choice, and a tool_choice with no tools counts too.
TOOL_SYSTEM_TOKENS = 804
# A built-in tool adds tokens its definition's bytes do not hold (the same
# page, "Specific tool pricing"), on top of TOOL_SYSTEM_TOKENS: bash 325
# (244 before Claude 4.7) and the text editor 974 (745 before), so a
# chosen 1,000 each. The computer tool set adds about 4,500 (4,590 on
# Sonnet 5), its older versions 466-499 plus about 735 per definition;
# the browser tool set about 6,600 (6,670 on Sonnet 5) and about 880 more
# with all its optional members. These include the tool-use system prompt,
# so a chosen 7,500 (8,304 with TOOL_SYSTEM_TOKENS) bounds the largest,
# 6,670 + 880 = 7,550, for any built-in type, read or not; a custom tool's
# definition is in the body's bytes.
SMALL_TOOL_TOKENS = 1000
SMALL_TOOLS = ("bash_", "text_editor_")
TOOL_SET_TOKENS = 7500
# The cap on a prompt, the context window: "1M tokens" for Claude Fable
# 5.1, Opus 5.5, Sonnet 5.5 and Haiku 5.5 (the "Context window" row of
# https://platform.claude.com/docs/en/about-claude/models/overview, read
# 2026-11-07), and for the older models of the table "Claude 4.6 and
# later models (except Claude Haiku 5.5) ... include the full 1M token
# context window" (https://platform.claude.com/docs/en/about-claude/pricing,
# "Long context pricing", read 2026-11-07). A prompt longer than its
# window is taken to be refused, unbilled.
MAX_PROMPT_TOKENS = 1_000_000
# The most output a request may name. No request reserves more than
# largest_reserve_micro, by which a launch on the route is admitted
# (api_route.refusal), only if the forwarder refuses one that names more.
# It is the most the claude CLI asks for: "the default is 32000 and the cap
# is 128000", and the CLI lowers a value above a model's cap to the cap
# (https://code.claude.com/docs/en/env-vars, CLAUDE_CODE_MAX_OUTPUT_TOKENS,
# read 2026-12-09).
MAX_OUTPUT_TOKENS = 128_000


def https_upstream(method, path, headers, body):
    """The real upstream: a verified TLS request to UPSTREAM_HOST. Returns an
    object with `status`, `content_type`, `headers`, `read1(size)` and
    `close()`."""
    conn = http.client.HTTPSConnection(
        UPSTREAM_HOST, timeout=UPSTREAM_TIMEOUT_S,
        context=ssl.create_default_context())
    conn.request(method, path, body=body, headers=headers)
    try:
        reply = conn.getresponse()
    except (OSError, http.client.HTTPException):
        conn.close()
        raise UpstreamLost("the upstream reply was lost") from None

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
    """Dollars for `usage` on `model`, a model `prices` holds (dollars per
    million tokens: input, output, cache_write, cache_read). A price with a
    `long` entry (api_prices.py) switches to it when the whole prompt is
    over `long_over_tokens`."""
    price = prices[model]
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


def objects(root, skip=lambda node: False):
    """Every JSON object in `root`, depth first, except those `skip` names
    and what they hold. It walks with a list, not by recursion: json parses
    a body nested deeper than Python's recursion limit allows a recursive
    walk."""
    stack = [root]
    while stack:
        node = stack.pop()
        if isinstance(node, list):
            stack.extend(reversed(node))
        elif isinstance(node, dict) and not skip(node):
            yield node
            stack.extend(reversed(list(node.values())))


def is_tool_use(node):
    """A tool_use block, whose input is the model's own JSON, sent back as
    text: it names nothing to fetch."""
    return node.get("type") == "tool_use"


def sends_thinking(body):
    """True if `body` sends a thinking or redacted_thinking block back,
    whose tokens no byte count bounds, so its prompt is taken at the cap
    (prompt_tokens). "The server decrypts
    the `signature` to reconstruct the original thinking for prompt
    construction", a redacted block's `data` is encrypted the same way, and
    kept thinking is "billed as input tokens like the rest of the
    conversation history"; no page gives its tokens per byte of signature
    (https://platform.claude.com/docs/en/build-with-claude/thinking,
    "Controlling thinking display", "Redacted thinking blocks" and
    "Thinking and the context window", read 2026-11-07)."""
    return any(block.get("type") in ("thinking", "redacted_thinking")
               for block in objects(body.get("messages"), skip=is_tool_use))


def fetched_source(node):
    """The first content source in `node` that the body does not hold
    (INLINE_SOURCES), as the text of a refusal, or None."""
    for block in objects(node, skip=is_tool_use):
        source = block.get("source")
        if isinstance(source, dict) and source.get("type") not in \
                INLINE_SOURCES.get(block.get("type"), ()):
            return "a %s source of type %s" % (
                block.get("type"), json.dumps(source.get("type")))
    return None


def image_data_bytes(messages):
    """The bytes of the base64 data of the images `messages` sends, those in
    a content list: a message's, a tool_result's, or a document's content
    source. Those are images, priced as IMAGE_TOKENS, not as text. An image
    elsewhere (a tool's schema, say) may be read as text, so it is not
    here. json.dumps writes a base64 string's characters one byte each,
    and any other character in more, so no more is counted than was
    sent."""
    total = 0
    contents = [message["content"] for message in
                (messages if isinstance(messages, list) else ())
                if isinstance(message, dict)
                and isinstance(message.get("content"), list)]
    while contents:
        for block in contents.pop():
            if not isinstance(block, dict):
                continue
            kind = block.get("type")
            source = block.get("source")
            source = source if isinstance(source, dict) else {}
            if kind == "image" and source.get("type") == "base64" and \
                    isinstance(source.get("data"), str):
                total += len(source["data"])
            elif kind == "tool_result" and \
                    isinstance(block.get("content"), list):
                contents.append(block["content"])
            elif kind == "document" and source.get("type") == "content" and \
                    isinstance(source.get("content"), list):
                contents.append(source["content"])
    return total


def prompt_tokens(body, body_bytes):
    """The most prompt tokens `body` can cost, sent as `body_bytes` bytes: a
    token per byte, but for the data of an image (image_data_bytes), plus
    what the bytes do not bound, capped at MAX_PROMPT_TOKENS. A body that
    sends thinking back (sends_thinking), whose tokens no byte holds, is the
    cap itself. That a byte of the JSON bounds a token of text is taken, not
    read: a token is at least one byte of the text, and the JSON of a text
    is no shorter than it, its framing included. Images, PDFs and tools are
    priced beyond their bytes from the docs (IMAGE_TOKENS on). Every base64
    image or document in the body counts, one in a tool definition too (more
    than it costs, never less), but not one in a tool_use input, the model's
    own JSON sent back as text, which its bytes bound
    (api_proxy_test.py:ReserveTest.
    test_the_prompt_bound_adds_what_the_bytes_do_not_bound)."""
    if sends_thinking(body):
        return MAX_PROMPT_TOKENS
    extra = 0
    if "tools" in body or "tool_choice" in body:
        extra += TOOL_SYSTEM_TOKENS
    for tool in body.get("tools") or ():
        kind = tool.get("type") if isinstance(tool, dict) else None
        if kind in (None, "custom"):
            continue
        extra += (SMALL_TOOL_TOKENS if isinstance(kind, str) and
                  kind.startswith(SMALL_TOOLS) else TOOL_SET_TOKENS)
    for block in objects(body, skip=is_tool_use):
        source = block.get("source")
        if not (isinstance(source, dict) and
                source.get("type") == "base64"):
            continue
        if block.get("type") == "image":
            extra += IMAGE_TOKENS
        elif block.get("type") == "document":
            extra += PDF_PAGE_TOKENS
    text_bytes = body_bytes - image_data_bytes(body.get("messages"))
    return min(text_bytes + extra, MAX_PROMPT_TOKENS)


def unpriced_request(body, headers):
    """Why the table cannot price this request, or None."""
    for beta in (headers.get("anthropic-beta") or "").split(","):
        if beta.strip() and beta.strip() not in ALLOWED_BETAS:
            return "the beta " + beta.strip()
    for key, allowed in STANDARD_REQUEST.items():
        if key in body and body[key] not in allowed:
            return "%s %s" % (key, json.dumps(body[key]))
    fetched = fetched_source([body.get("system"), body.get("messages")])
    if fetched:
        return fetched
    if "mcp_servers" in body:
        return "mcp_servers"
    # "When using structured outputs, Claude automatically receives an
    # additional system prompt" that "costs you tokens like any other system
    # prompt", of a size the page does not give, so no reserve bounds it.
    # Structured outputs are JSON outputs (output_config.format) and strict
    # tool use (strict: true); the page does not say the prompt is only the
    # first's, so both are refused
    # (https://platform.claude.com/docs/en/build-with-claude/
    # structured-outputs, its opening list and "Prompt modification and
    # token costs", read 2026-11-07). output_format, the old name, needs a
    # beta: refused above.
    config = body.get("output_config")
    if isinstance(config, dict) and "format" in config:
        return "output_config.format"
    for tool in body.get("tools") or ():
        kind = tool.get("type") if isinstance(tool, dict) else None
        if isinstance(kind, str) and kind.startswith(SERVER_TOOLS):
            return "the server tool " + kind
        if isinstance(tool, dict) and tool.get("strict") not in (None, False):
            return "strict tool use"
    if any(node.get("ttl") == "1h" for node in objects(body)):
        return "the one-hour cache write"
    return None


def is_zero_count(value):
    return isinstance(value, (int, float)) and not isinstance(
        value, bool) and value == 0


def unpriced_usage(usage):
    """True if `usage` has what the table does not price: a non-zero count
    it does not cover, a non-standard tier, or a value of a shape it does
    not know."""
    for key, value in usage.items():
        if key in USAGE_KEYS:
            continue
        if key in STANDARD_USAGE:
            if value not in STANDARD_USAGE[key]:
                return True
        elif isinstance(value, dict):
            if unpriced_usage({k: v for k, v in value.items()
                               if k not in COUNTED_ELSEWHERE.get(key, ())}):
                return True
        elif not (value is None or is_zero_count(value)):
            return True
    return False


def serialize(parsed):
    """The bytes of a parsed body to send upstream, which are the bytes its
    reserve counts, a token per byte: compact, and in UTF-8 rather than
    \\uXXXX escapes (6 bytes for a character of at most 3). A string with a
    lone surrogate, which JSON allows and UTF-8 cannot encode, goes up in
    ASCII escapes instead. Not byte for byte what the client sent: a
    number may come out longer (1E2 is 100.0), so a body near MAX_BODY can
    leave over the API's limit: its 413 is charged nothing, as any error
    reply is."""
    try:
        return json.dumps(parsed, separators=(",", ":"),
                          ensure_ascii=False).encode()
    except UnicodeEncodeError:
        return json.dumps(parsed, separators=(",", ":")).encode()


def is_count(value):
    return isinstance(value, int) and not isinstance(value, bool)


def merge_usage(total, usage):
    """Raises each priced count of `total` to that of `usage`; False if one
    is neither an integer nor null, a count the reply did not give.

    A stream's counts are cumulative, so the larger is the later, and no
    usage, whole or malformed, lowers a count once seen: what is charged
    from `total` is at least every count the reply gave. The maximum is
    deliberate: a count it raises past the reply's true one only
    over-charges, which is safe for the money (at worst it poisons the
    proxy with OVER_RESERVE, a cost to its availability only), and a usage
    malformed by the API is already off its contract."""
    whole = True
    for key in USAGE_KEYS:
        value = usage.get(key)
        if is_count(value):
            total[key] = max(total.get(key, 0), value)
        elif value is not None:
            whole = False
    return whole


class UsageReader:
    """Collects the `usage` of a reply as it streams past: a server-sent
    stream (message_start, then message_delta, whose counts are cumulative)
    or one JSON body. `final` is True once the reply's whole usage is known:
    a stream's message_delta usage, or a whole body's usage. A usage that is
    not an object, or a priced count that is not an integer, leaves the
    reply's cost unknown (`malformed`)."""

    def __init__(self, streamed):
        self.streamed = streamed
        self.usage = {}
        self.final = False
        # True once a whole usage, with none malformed before it, gave the
        # prompt's input_tokens as an integer (message_start's does): what
        # the prompt cost is known.
        self.prompt_seen = False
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
        if not merge_usage(self.usage, usage):
            self.malformed = True
        elif not self.malformed and is_count(usage.get("input_tokens")):
            # From the usage just read, whole, with none malformed before:
            # the running total also holds counts of a malformed usage.
            self.prompt_seen = True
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


class UpstreamLost(OSError):
    """The upstream had the whole request, then its reply was lost: what
    it cost is not known."""


def reserve_micro(price, prompt, max_tokens):
    """The most a request can cost, in whole micro-dollars rounded up (a
    price in dollars per million tokens times tokens is micro-dollars):
    max_tokens output tokens at the highest output price, plus `prompt`
    tokens (prompt_tokens) at the highest prompt price (input, cache write
    or cache read), each over every tier of `price` (api_prices.py).
    max_tokens bounds the output, thinking included.

    The bound rests on the docs prompt_tokens cites. Where a reply's prompt
    is seen, the bound is checked: a reply that costs more than its
    reserve, or whose prompt with max_tokens of output could, poisons the
    proxy (OVER_RESERVE). A reply whose usage is never seen whole is
    charged its reserve, and poisons nothing."""
    output, top = top_prices(price)
    return math.ceil(max_tokens * output + prompt * top)


def largest_reserve_micro(price):
    """The most any request the forwarder admits can reserve at `price`:
    both ceilings, MAX_PROMPT_TOKENS (a request that sends thinking back
    reserves it, prompt_tokens) and MAX_OUTPUT_TOKENS."""
    return reserve_micro(price, MAX_PROMPT_TOKENS, MAX_OUTPUT_TOKENS)


def top_prices(price):
    """The highest output price and the highest prompt price (input, cache
    write or cache read) over every tier of `price`."""
    tiers = [price] + ([price["long"]] if "long" in price else [])
    return (max(tier["output"] for tier in tiers),
            max(tier[kind] for tier in tiers
                for kind in ("input", "cache_write", "cache_read")))


class Reservation:
    """An admitted request's reserve, a row in the ledger until a cost
    settles it."""

    def __init__(self, key, model, micro):
        self.key = key
        self.model = model
        self.micro = micro
        self.usd = micro / 1e6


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
        self.close_reservation()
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
        # The reservation of an admitted request, closed by charge() once.
        self.reservation = None
        # True once the upstream has a request it may bill.
        self.sent = False
        # What max_tokens of output can cost at most, in dollars.
        self.max_output_usd = 0.0
        try:
            self.post()
        except (OSError, http.client.HTTPException):
            # The client left mid-request: nothing to answer.
            pass
        except Exception:  # noqa: BLE001 - its text could quote the key
            # No text: an exception can quote what it was building.
            try:
                self.fail(500, "internal error")
            except OSError:
                pass
        finally:
            self.close_reservation()

    def close_reservation(self):
        """Charges a reservation still open, before any reply ends, so a
        client sees its charge in the ledger once it has the reply: nothing
        if nothing went upstream, else the reserve, since what it cost is
        not known."""
        if self.reservation is None:
            return
        if self.sent:
            self.charge(self.reservation.usd, bound=True)
        else:
            self.charge(0.0)

    def charge(self, cost, poison=None, bound=False):
        self.server.proxy.settle(self.reservation, cost, poison, bound)
        self.reservation = None

    def post(self):
        """Handles one request; self.reservation is the reserve it holds."""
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
        except (ValueError, RecursionError):
            # Not JSON, or nested deeper than json parses: refused below.
            pass
        # count_tokens is free (https://platform.claude.com/docs/en/
        # build-with-claude/token-counting, "Pricing and rate limits", read
        # 2026-11-08), so it is neither checked nor charged, and its headers,
        # betas included, go up as sent.
        charged = path == MESSAGES
        model = parsed.get("model") if isinstance(parsed, dict) else None
        if not isinstance(parsed, dict) or (
                charged and not isinstance(model, str)):
            return self.fail(400, "request names no model")
        # Read before any reservation, so a missing key touches no ledger.
        key = proxy.read_key()
        if key is None:
            return self.fail(503, "the API key cannot be read: refused")
        data, refusal = self.prepare(charged, parsed, model)
        if refusal:
            return self.fail(*refusal)
        headers = {name: self.headers[name] for name in PASSED_HEADERS
                   if self.headers.get(name)}
        headers["x-api-key"] = key
        headers["accept-encoding"] = "identity"
        # The headers hold the key until this request ends; it is a local.
        try:
            reply = proxy.upstream("POST", self.path, headers, data)
        except UpstreamLost:
            # Sent whole, then lost: the upstream may bill it.
            self.sent = True
            return self.fail(502, "the upstream reply was lost")
        except (OSError, http.client.HTTPException):
            return self.fail(502, "the upstream request failed")
        self.sent = True
        self.forward(reply, model)

    def prepare(self, charged, parsed, model):
        """The bytes to send upstream, or (None, (status, message)) for a
        refusal. A charged request is checked and set to the standard tier
        before the body is serialized, once, and admitted
        (self.reservation) on the bytes that go upstream."""
        if charged:
            refusal = self.check(parsed, model)
            if refusal:
                return None, refusal
            parsed["service_tier"] = STANDARD_ONLY
            output, _ = top_prices(self.server.proxy.prices[model])
            self.max_output_usd = parsed["max_tokens"] * output / 1e6
        data = serialize(parsed)
        if not charged:
            return data, None
        proxy = self.server.proxy
        self.reservation, refusal = proxy.admit(model, reserve_micro(
            proxy.prices[model], prompt_tokens(parsed, len(data)),
            parsed["max_tokens"]))
        return data, refusal

    def check(self, parsed, model):
        """Why a charged request is refused, as (status, message), or
        None."""
        if model not in self.server.proxy.prices:
            return 400, "no price for model %s: refused" % model
        why = unpriced_request(parsed, self.headers)
        if why:
            return 400, "no price for %s: refused" % why
        max_tokens = parsed.get("max_tokens")
        if not is_count(max_tokens) or max_tokens <= 0:
            return 400, "request has no max_tokens: its cost has no bound"
        if max_tokens > MAX_OUTPUT_TOKENS:
            return 400, ("request names max_tokens %d, over the %d the "
                         "launch's credit check counts: refused" % (
                             max_tokens, MAX_OUTPUT_TOKENS))
        return None

    def forward(self, reply, model):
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
        if self.reservation is not None and reply.status != 200:
            # An error reply is not billed.
            self.charge(0.0)
        elif self.reservation is not None:
            seen = price_cost(proxy.prices, model, reader.usage)
            if reader.final and not reader.malformed:
                self.charge(seen, UNPRICED if reader.unpriced else None)
            else:
                # The usage is unknown, a routine break (an overloaded_error
                # mid-stream, a reset, the upstream timeout): charge what
                # bounds the request, and go on. Once the
                # prompt was seen, the reply costs at most that prompt and
                # max_tokens of output: charged that if it is more than the
                # reserve, so the bound that failed poisons (OVER_RESERVE).
                bound = self.reservation.usd
                if reader.prompt_seen:
                    bound = max(bound, self.max_output_usd + price_cost(
                        proxy.prices, model, dict(reader.usage,
                                                  output_tokens=0)))
                self.charge(max(seen, bound), bound=True)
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
    # handle_request() is called only once the listener is readable; 0 makes
    # it take that connection and never wait (socketserver docs:
    # BaseServer.timeout, handle_request).
    timeout = 0

    def handle_error(self, request, client_address):
        """Prints no exception text: it could quote the key."""
        sys.stderr.write("dcfs-api-proxy: a request failed\n")


class Proxy:
    """One run's forwarder."""

    def __init__(self, key_file, ledger, prices, upstream, run, log_path,
                 now):
        self.key_file = key_file
        self.ledger = ledger
        # A private copy, read-only at the top (its inner dicts are not):
        # nothing here writes it and a caller's later change does not reach
        # it, so a model admitted has its price when its reply is charged.
        self.prices = types.MappingProxyType(copy.deepcopy(prices))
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
        self.poisoned = None

    def read_key(self):
        try:
            with open(self.key_file, encoding="utf-8") as f:
                key = f.read().strip()
        except (OSError, UnicodeDecodeError):
            return None
        return key if KEY_PATTERN.fullmatch(key) else None

    def admit(self, model, micro):
        """Reserves `micro`, a request's most cost in micro-dollars, in the
        ledger; returns (reservation, None), or (None, (status, message))
        for a refusal. Under the ledger's flock the check and the
        reservation are one step for every proxy that shares the ledger,
        and the spend read counts each reservation still open, a request in
        flight in any run."""
        reservation = Reservation(secrets.token_hex(16), model, micro)
        try:
            with api_credit.locked(self.ledger):
                return self.admit_locked(reservation)
        except OSError:
            return None, (503, "the credit ledger's lock cannot be taken: "
                          "refused")

    def admit_locked(self, reservation):
        """admit(), under the ledger's flock."""
        # Read under the flock: settle() writes a marker before its cost
        # row, under the same flock, so no run admits on a ledger whose
        # poisoning it could have seen.
        reason = self.poisoned or api_credit.poisoned(self.ledger)
        if reason:
            return None, (503, "the proxy stopped charging: " + reason)
        try:
            left = api_credit.remaining_micro(self.ledger, self.now())
        except api_credit.CreditError as e:
            return None, (503, "the credit ledger cannot be counted: "
                          "refused (%s)" % e)
        try:
            mine = api_credit.run_spent_locked(self.ledger, self.run)
        except api_credit.CreditError:
            return None, (503, "the credit ledger is unreadable: refused")
        if round(mine * 1e6) + reservation.micro > api_credit.RUN_MAX_MICRO:
            return None, (403, (
                "API run limit reached: this run has spent or reserved "
                "$%.2f and this request reserves $%.2f of the $%.2f a run "
                "may use" % (mine, reservation.usd,
                             api_credit.RUN_MAX_MICRO / 1e6)))
        try:
            unread = api_credit.unread_micro(self.ledger, self.now())
        except api_credit.CreditError as e:
            return None, (503, "the credit ledger cannot be counted: "
                          "refused (%s)" % e)
        why = api_credit.admissible(
            self.ledger, left, unread, reservation.micro)
        if why == "unmeasured":
            return None, (403, api_credit.unmeasured_text(self.ledger))
        if why == "unread":
            return None, (403, (
                "API unread limit reached: the ledger holds $%.2f since "
                "the Console's last confirmed reading and this request "
                "reserves $%.2f, of the $%.2f allowed before the Console "
                "confirms a reading, which needs a pause of %d minutes with "
                "no run (run %s after it); "
                "an orphan reservation counts until a cost row settles it, and "
                "a row dated in the future keeps the ledger busy until its "
                "date (api_credit.py)"
                % (unread / 1e6, reservation.usd,
                   api_credit.UNREAD_MAX_MICRO / 1e6,
                   api_credit.LAG_SETTLE_SECONDS // 60,
                   api_credit.HAND_READ)))
        if why == "credit":
            return None, (403, (
                "API credit exhausted: $%.2f left by the Console's reading "
                "and the ledger since, of which $%.2f is kept back; this "
                "request reserves $%.2f"
                % (left / 1e6, api_credit.MARGIN_MICRO / 1e6,
                   reservation.usd)))
        if why is not None:
            # A reason this code does not know refuses too, a falsy one
            # ("", 0) included: only None admits.
            return None, (403, "API admission refused: %s" % why)
        try:
            api_credit.reserve(self.ledger, self.now(), reservation.model,
                               reservation.usd, self.run, reservation.key)
        except (OSError, api_credit.CreditError):
            self.poison("a ledger write failed")
            return None, (503, "the credit ledger cannot be written: "
                          "refused")
        return reservation, None

    def settle(self, reservation, cost, poison=None, bound=False):
        """Writes a request's cost to the ledger, which closes its
        reservation (`bound`: it is charged as the most it could cost, its
        usage unseen: api_credit.record); a failed write, a cost over the
        reserve (the bound failed), or a reply the table cannot price
        (`poison`, the reason), stops the proxy (503 from then on)."""
        if cost > reservation.usd:
            poison = poison or OVER_RESERVE
        try:
            with api_credit.locked(self.ledger):
                # The marker before the cost row, and a failed write's
                # marker before the flock is let go: a run that reads the
                # ledger after this finds the marker too.
                if poison:
                    self.poison(poison)
                try:
                    api_credit.record(self.ledger, self.dated(),
                                      reservation.model, cost, self.run,
                                      settles=reservation.key, bound=bound)
                except (OSError, api_credit.CreditError):
                    self.poison("a ledger write failed")
        except OSError:
            # The flock could not be taken: nothing was written.
            self.poison("a ledger write failed")

    def dated(self):
        """The time for a cost row: the clock, but never before the
        Console reading the counts start from, or a clock stepped back
        since it would date the cost where no count sees it
        (api_credit.check_clock refuses the admissions meanwhile)."""
        now = self.now()
        try:
            return max(now, api_credit.reading(self.ledger)[1])
        except api_credit.CreditError:
            # The reading file was removed or corrupted since the request
            # was admitted: the clock is all there is, and it is safe, for
            # admission fails closed without a reading.
            return now

    def poison(self, reason):
        """Stops charging: this proxy at once, and every proxy on the
        ledger through its marker (api_credit.poison), which a human
        deletes."""
        if not self.poisoned:
            # A plain assignment; a race between two reasons keeps either.
            self.poisoned = reason
        try:
            api_credit.poison(self.ledger, reason)
        except (OSError, api_credit.CreditError):
            # This proxy still refuses; the next run will not know.
            sys.stderr.write("dcfs-api-proxy: the poison marker beside the "
                             "ledger could not be written\n")

    def note(self, line):
        with self.lock:
            try:
                with open(self.log_path, "a", encoding="utf-8") as f:
                    f.write(line + "\n")
            except OSError:
                # The log is a convenience; the ledger is not.
                pass

    def start(self):
        self.wake = os.pipe()
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def serve(self):
        """Serves until stop() writes to the wake pipe. The wait is a select
        with no timeout on the listener and the pipe, so stop() wakes it
        (selectors: select(timeout=None) waits until a registered object is
        ready, https://docs.python.org/3/library/selectors.html; os.pipe,
        https://docs.python.org/3/library/os.html#os.pipe). A crash is
        reported in one line with no exception text, which could quote what
        it was handling, and the listener is closed."""
        try:
            with selectors.DefaultSelector() as selector:
                selector.register(self.server, selectors.EVENT_READ)
                selector.register(self.wake[0], selectors.EVENT_READ)
                while True:
                    ready = [key.fileobj for key, _ in selector.select()]
                    if self.wake[0] in ready:
                        return
                    self.server.handle_request()
        except Exception:  # noqa: BLE001 - its text could quote the key
            sys.stderr.write("dcfs-api-proxy: the server stopped serving\n")
            # Nothing accepts any more: refuse new clients rather than
            # leave them waiting in the listener's queue.
            self.server.socket.close()

    def stop(self):
        """Stops serving, then waits for each request in flight to end."""
        if self.thread is not None:
            if os.write(self.wake[1], b"x") != 1:
                raise OSError("a short write to the stop pipe")
            self.thread.join()
            self.thread = None
            for fd in self.wake:
                os.close(fd)
        self.server.server_close()
