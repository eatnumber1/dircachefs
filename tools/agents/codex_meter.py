# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Reads the ChatGPT Plus usage meter.

`read_status` takes the active ChatGPT credential from OpenCode's own database
(opened read-only), sends `GET https://chatgpt.com/backend-api/wham/usage` with
the bearer token and `ChatGPT-Account-Id`, and returns the plan's two windows
(five-hour and week) with what each has used and when it resets. The meter
varies, so callers read it at the moment of use (docs/style.md, "No
statistical methods on things which can be known definitively"). The token and
the account id are held in a `Credential` that does not show them, and no
message, error or output of this module contains either.

The endpoint is the one OpenAI's Codex client reads for /status
(openai/codex, `codex-rs/backend-client/src/client/rate_limit_resets.rs`,
`rate_limit_status_url` and `get_rate_limit_status`; the headers are
`codex-rs/backend-client/src/client.rs`, `headers`). Its payload is
`codex-rs/codex-backend-openapi-models/src/models/rate_limit_status_payload.rs`,
`rate_limit_status_details.rs` and `rate_limit_window_snapshot.rs`, and one
live read on 2026-10-24. A response of another shape is a `CodexMeterError`,
not a guess.

Only a token OpenCode got by its `chatgpt-headless` or `chatgpt-browser`
login is accepted: it is for chatgpt.com/backend-api/codex
(anomalyco/opencode, `packages/core/src/plugin/provider/openai.ts`). The
`chatgpt-token-sharing` login goes to api.openai.com/v1
(`packages/core/src/plugin/provider/chatgpt.ts`) and its token got HTTP 401
from /wham/usage on 2026-10-24.

`limit_reset` is the time a "usage limit has been reached" refusal waits for:
the later reset of the windows that are used up. foreman.py and model_chain.py
refuse and skip a used-up window with it, and `--reset` prints it for a foreman
that wants a time to resume at (tools/agents/README.md, "ChatGPT Plus guard").

Run `python3 -I tools/agents/codex_meter.py` to print the windows.
"""

import argparse
import dataclasses
import datetime
import http.client
import json
import os
import re
import sqlite3
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

USAGE_URL = "https://chatgpt.com/backend-api/wham/usage"
# Bounds a request that cannot say it is stuck (docs/rules/style/no-timers.md,
# rule-no-timers). The same bound as opencode_go.py; the live read on
# 2026-10-24 answered before it. The 15 s is a bound on waiting, not a
# measurement; russ approved 2026-11-05 (F485: one timeout per external call,
# no retry).
TIMEOUT_S = 15
# What Codex sends when it has no other agent (codex-rs/backend-client/src/
# client.rs, `headers`); the live read on 2026-10-24 used it and got HTTP 200.
USER_AGENT = "codex-cli"
# The windows of rate_limit, five-hour first (rate_limit_status_details.rs).
WINDOWS = ("primary", "secondary")
# What a window of this length is called when printed: the Plus plan's two
# windows (https://learn.chatgpt.com/docs/pricing; the live read on
# 2026-10-24 gave limit_window_seconds 18000 and 604800).
WINDOW_LABELS = {18000: "five-hour", 604800: "week"}
# The OpenCode login methods whose token is for chatgpt.com/backend-api
# (openai.ts, `browserMethodID` and `headlessMethodID`).
METHOD_IDS = ("chatgpt-headless", "chatgpt-browser")
# What http.client accepts in a header value without raising: printable ASCII
# and no whitespace. A bearer token or an account id is that; anything else is
# refused before a request is built.
HEADER_SAFE = re.compile(r"[\x21-\x7e]+")
# The credential's row: the active one for the integration, newest first, as
# OpenCode's own Credential.Service reads it (packages/core/src/credential.ts).
CREDENTIAL_QUERY = (
    "SELECT value FROM credential WHERE integration_id = 'openai' "
    "AND active = 1 ORDER BY time_created DESC, id DESC LIMIT 1"
)


class CodexMeterError(Exception):
    """The meter could not be read; the message is ready to print."""


@dataclasses.dataclass(frozen=True)
class Credential:
    """`expires_ms` is None when the credential does not say."""

    token: str = dataclasses.field(repr=False)
    account_id: str = dataclasses.field(repr=False)
    expires_ms: int | None


@dataclasses.dataclass(frozen=True)
class Window:
    """One window: `used_percent` of its `window_seconds` long span."""

    name: str
    used_percent: float
    window_seconds: int
    resets: datetime.datetime

    @property
    def label(self):
        return WINDOW_LABELS.get(
            self.window_seconds, "%d-second" % self.window_seconds)

    @property
    def used_up(self):
        return self.used_percent >= 100


@dataclasses.dataclass(frozen=True)
class CodexStatus:
    """`windows` by name, in WINDOWS order."""

    plan_type: str
    allowed: bool
    limit_reached: bool
    windows: dict


def limit_reset(status):
    """When the windows that are used up reset: the latest of them, or None.

    A window is open again once it resets, so while both are used up the
    wait is for the later one.
    """
    resets = [w.resets for w in status.windows.values() if w.used_up]
    return max(resets) if resets else None


def db_path(home):
    return os.path.join(home, ".local", "share", "opencode", "opencode.db")


def read_credential(path):
    """The active `openai` ChatGPT credential in the database at `path`."""
    uri = "file:%s?mode=ro" % urllib.parse.quote(path)
    try:
        # timeout=0: the default 5 s installs a sleeping busy handler, a hidden
        # timer (docs/style.md 1.11, 1.12); a locked database fails at once.
        con = sqlite3.connect(uri, uri=True, timeout=0)
        try:
            row = con.execute(CREDENTIAL_QUERY).fetchone()
        finally:
            con.close()
    except sqlite3.Error as e:
        raise CodexMeterError("cannot read %s: %s" % (path, e)) from e
    if row is None:
        raise CodexMeterError("no active 'openai' credential in %s" % path)
    # Nothing below puts the value, which holds the token, in a message.
    try:
        value = json.loads(row[0])
    except ValueError:
        raise CodexMeterError(
            "the 'openai' credential in %s is not JSON" % path) from None
    if not isinstance(value, dict) or value.get("type") != "oauth":
        raise CodexMeterError(
            "the active 'openai' credential in %s is not an oauth credential"
            % path)
    method = value.get("methodID")
    if method not in METHOD_IDS:
        raise CodexMeterError(
            "the active 'openai' credential in %s was made by the login "
            "method %s; /wham/usage needs one made by %s (connect OpenAI in "
            "OpenCode again with the browser or device-code ChatGPT login)"
            % (path, method if isinstance(method, str) else "(none)",
               " or ".join(METHOD_IDS)))
    token = value.get("access")
    if not isinstance(token, str) or not token:
        raise CodexMeterError(
            "the active 'openai' credential in %s has no access token" % path)
    metadata = value.get("metadata")
    account = metadata.get("accountID") if isinstance(metadata, dict) else None
    if not isinstance(account, str) or not account:
        raise CodexMeterError(
            "the active 'openai' credential in %s has no metadata.accountID"
            % path)
    expires = value.get("expires")
    if expires is not None and (
            isinstance(expires, bool) or not isinstance(expires, int)):
        raise CodexMeterError(
            "the active 'openai' credential in %s has an expiry that is not "
            "a number of milliseconds" % path)
    # http.client quotes a refused header value in its error, so the value is
    # checked here and never named.
    for what, text in (("access token", token), ("account id", account)):
        if not HEADER_SAFE.fullmatch(text):
            raise CodexMeterError(
                "the active 'openai' credential in %s has an %s that is not "
                "printable ASCII without spaces" % (path, what))
    return Credential(token, account, expires)


def _number(obj, key, where):
    number = obj.get(key)
    if isinstance(number, bool) or not isinstance(number, (int, float)):
        raise CodexMeterError(
            "wham usage: %s.%s is missing or not a number" % (where, key))
    return number


def _flag(obj, key, where):
    flag = obj.get(key)
    if not isinstance(flag, bool):
        raise CodexMeterError(
            "wham usage: %s.%s is missing or not a boolean" % (where, key))
    return flag


def _window(name, snapshot):
    where = "rate_limit.%s_window" % name
    if not isinstance(snapshot, dict):
        raise CodexMeterError(
            "wham usage: %s is missing or not an object" % where)
    used = _number(snapshot, "used_percent", where)
    if used < 0:
        raise CodexMeterError(
            "wham usage: %s.used_percent is negative" % where)
    seconds = _number(snapshot, "limit_window_seconds", where)
    if seconds <= 0 or seconds != int(seconds):
        raise CodexMeterError(
            "wham usage: %s.limit_window_seconds must be a positive whole "
            "number" % where)
    reset_at = _number(snapshot, "reset_at", where)
    try:
        resets = datetime.datetime.fromtimestamp(
            reset_at, datetime.timezone.utc)
    except (OverflowError, OSError, ValueError):
        raise CodexMeterError(
            "wham usage: %s.reset_at is not a time" % where) from None
    return Window(name, used, int(seconds), resets)


def parse_status(text):
    """The CodexStatus in the response body `text`; any other shape raises."""
    try:
        status = json.loads(text)
    except ValueError:
        raise CodexMeterError("wham usage: the response is not JSON") from None
    if not isinstance(status, dict):
        raise CodexMeterError("wham usage: the response is not a JSON object")
    plan = status.get("plan_type")
    if not isinstance(plan, str) or not plan:
        raise CodexMeterError(
            "wham usage: plan_type is missing or not a string")
    limit = status.get("rate_limit")
    if not isinstance(limit, dict):
        raise CodexMeterError(
            "wham usage: rate_limit is missing or not an object")
    allowed = _flag(limit, "allowed", "rate_limit")
    reached = _flag(limit, "limit_reached", "rate_limit")
    windows = {
        name: _window(name, limit.get(name + "_window")) for name in WINDOWS}
    return CodexStatus(plan, allowed, reached, windows)


class _RefuseRedirects(urllib.request.HTTPRedirectHandler):
    """urllib's default handler sends Authorization and ChatGPT-Account-Id to
    the Location, including an http one; a 3xx is an HTTPError here instead."""

    def redirect_request(self, *args, **kwargs):
        return None


def make_opener(*handlers):
    """An opener that follows no redirect; `handlers` are added to it."""
    return urllib.request.build_opener(_RefuseRedirects, *handlers)


def _utc(seconds):
    return datetime.datetime.fromtimestamp(
        seconds, datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def fetch_status(credential, urlopen=None, now=None):
    """The body of GET USAGE_URL, authenticated as Codex is.

    `now` is the time in seconds since the epoch (default: the clock).
    """
    now = time.time() if now is None else now
    # The token is not refreshed here: OpenCode owns the refresh token, and a
    # second refresh would invalidate the one it holds.
    if credential.expires_ms is not None and now * 1000 >= credential.expires_ms:
        raise CodexMeterError(
            "the access token expired at %s; OpenCode refreshes it when it "
            "runs, this tool does not refresh it"
            % _utc(credential.expires_ms / 1000))
    headers = {
        "Authorization": "Bearer " + credential.token,
        "ChatGPT-Account-Id": credential.account_id,
        "Accept": "application/json",
        "User-Agent": USER_AGENT,
    }
    request = urllib.request.Request(USAGE_URL, headers=headers)
    urlopen = urlopen or make_opener().open
    # The errors below name the status or the transport's reason, never the
    # request: it holds the token and the account id.
    try:
        with urlopen(request, timeout=TIMEOUT_S) as response:
            return response.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as e:
        hint = (" (chatgpt.com refused the token)" if e.code == 401 else "")
        raise CodexMeterError("wham usage: HTTP %d%s" % (e.code, hint)) from None
    except urllib.error.URLError as e:
        raise CodexMeterError(
            "wham usage: cannot reach chatgpt.com: %s" % e.reason) from None
    except (OSError, http.client.HTTPException) as e:
        raise CodexMeterError("wham usage: %s" % e) from None
    except ValueError:
        # http.client.putheader quotes the refused value, token included.
        raise CodexMeterError(
            "wham usage: the credential is not a valid header value"
        ) from None


def read_status(path, urlopen=None, now=None):
    """The CodexStatus now, with the credential from the database at `path`."""
    return parse_status(fetch_status(read_credential(path), urlopen, now))


def format_windows(status):
    """One line per window: its label, percent used and when it resets."""
    return ["%-9s %5.1f%% used  resets %s" % (
        window.label, window.used_percent, _utc(window.resets.timestamp()))
            for window in status.windows.values()]


def format_plan(status):
    return "plan %s: %s, limit %s" % (
        status.plan_type, "allowed" if status.allowed else "not allowed",
        "reached" if status.limit_reached else "not reached")


def status_json(status):
    """The status as a JSON-ready dict, windows keyed by their name."""
    return {
        "plan_type": status.plan_type,
        "allowed": status.allowed,
        "limit_reached": status.limit_reached,
        "windows": {
            name: {
                "label": window.label,
                "used_percent": window.used_percent,
                "window_seconds": window.window_seconds,
                "resets_at": _utc(window.resets.timestamp()),
            } for name, window in status.windows.items()},
    }


def main(argv, stdout=None, stderr=None, urlopen=None, environ=None,
         now=None):
    """Prints the plan and its windows; returns the exit code."""
    out = stdout or sys.stdout
    err = stderr or sys.stderr
    environ = os.environ if environ is None else environ
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument(
        "--db", help="OpenCode's database (default: under $HOME)")
    parser.add_argument(
        "--json", action="store_true", help="print one JSON object")
    parser.add_argument(
        "--reset", action="store_true",
        help="print only when the windows that are used up reset (exit 1 if "
        "none is)")
    try:
        args = parser.parse_args(argv)
    except SystemExit as e:
        return e.code
    path = args.db or db_path(environ.get("HOME", "/"))
    try:
        status = read_status(path, urlopen, now)
    except CodexMeterError as e:
        err.write("codex_meter: %s\n" % e)
        return 1
    if args.reset:
        reset = limit_reset(status)
        if reset is None:
            err.write("codex_meter: no window is used up\n")
            return 1
        out.write(_utc(reset.timestamp()) + "\n")
        return 0
    if args.json:
        out.write(json.dumps(status_json(status), indent=2) + "\n")
    else:
        out.write("\n".join([format_plan(status)] + format_windows(status))
                  + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
