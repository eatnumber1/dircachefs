# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Reads the OpenCode Go usage meter.

`read_status` takes the `opencode` credential from OpenCode's own database
(opened read-only), sends `GET https://opencode.ai/console/api/go/status` with
the bearer token and `x-org-id`, and returns the three windows (five-hour,
week, month) with what each has used, its limit and when it resets. The
meter varies, so callers read it at the moment of use (docs/style.md, "No
statistical methods on things which can be known definitively"). The token is
held in a `Credential` that does not show it, and no message, error or output
of this module contains it or the org id.

The endpoint is undocumented. Its shape, its authentication and the
credential's place in the database are from the OpenCode sources
(anomalyco/opencode, packages/core/src/credential.ts and
packages/core/src/plugin/provider/opencode.ts, `credentialHeaders`) and three
live reads on 2026-10-24. A response of another shape is a `GoMeterError`,
not a guess.

Run `python3 -I tools/agents/opencode_go.py` to print the windows.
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
import urllib.error
import urllib.parse
import urllib.request

STATUS_URL = "https://opencode.ai/console/api/go/status"
# Bounds a request that cannot say it is stuck (docs/rules/style/no-timers.md,
# rule-no-timers). The console answered in well under a second on 2026-10-24
# (the investigation's three reads); the callers wait on this before they can
# pick a model. The 15 s is a bound on waiting, not a measurement; russ
# approved 2026-11-05 (F485: one timeout per external call, no retry).
TIMEOUT_S = 15
# Cloudflare in front of opencode.ai refuses urllib's default
# `Python-urllib/3.x` agent: live on 2026-10-24 the request got HTTP 403
# "Error 1010: Access denied" (the response's own `type` links Cloudflare's
# error-1010 page, developers.cloudflare.com/support/troubleshooting/
# http-status-codes/cloudflare-1xxx-errors/error-1010/), and the same request
# with another agent got 200.
USER_AGENT = "dcfs-opencode-go-meter/1"
# The windows of access.meters, in the order the console shows them.
WINDOWS = ("fiveHour", "week", "month")
# What a window is called when printed.
WINDOW_LABELS = {"fiveHour": "five-hour", "week": "week", "month": "month"}
# What http.client accepts in a header value without raising: printable ASCII
# and no whitespace. A bearer token or an org id is that (RFC 6750 section 2.1
# token68 is a subset); anything else is refused before a request is built.
HEADER_SAFE = re.compile(r"[\x21-\x7e]+")
# The credential's row: the one OpenCode's own Credential.Service reads
# (packages/core/src/credential.ts), the active one, newest first.
CREDENTIAL_QUERY = (
    "SELECT value FROM credential WHERE integration_id = 'opencode' "
    "ORDER BY active DESC, time_created DESC, id DESC LIMIT 1"
)


class GoMeterError(Exception):
    """The meter could not be read; the message is ready to print."""


@dataclasses.dataclass(frozen=True)
class Credential:
    token: str = dataclasses.field(repr=False)
    org_id: str | None = dataclasses.field(repr=False)


@dataclasses.dataclass(frozen=True)
class Window:
    """One window: `used` and `limit` in micro-cents (1 USD = 10**8).

    `starts` and `resets` are None for a five-hour window that has not begun:
    it starts at the first use.
    """

    name: str
    used: int
    limit: int
    starts: datetime.datetime | None
    resets: datetime.datetime | None

    @property
    def percent(self):
        return min(100.0, self.used / self.limit * 100)

    @property
    def used_up(self):
        return self.used >= self.limit


@dataclasses.dataclass(frozen=True)
class GoStatus:
    """`windows` by name, in WINDOWS order."""

    windows: dict


def db_path(home):
    return os.path.join(home, ".local", "share", "opencode", "opencode.db")


def read_credential(path):
    """The `opencode` credential in the database at `path`, read-only."""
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
        raise GoMeterError("cannot read %s: %s" % (path, e)) from e
    if row is None:
        raise GoMeterError("no 'opencode' credential in %s" % path)
    # Nothing below puts the value, which holds the token, in a message.
    try:
        value = json.loads(row[0])
    except ValueError:
        raise GoMeterError(
            "the 'opencode' credential in %s is not JSON" % path) from None
    secret = {"oauth": "access", "key": "key"}.get(
        value.get("type") if isinstance(value, dict) else None)
    token = value.get(secret) if secret else None
    if not isinstance(token, str) or not token:
        raise GoMeterError(
            "the 'opencode' credential in %s is neither an oauth credential "
            "with an access token nor a key" % path)
    metadata = value.get("metadata")
    org_id = metadata.get("orgID") if isinstance(metadata, dict) else None
    org_id = org_id if isinstance(org_id, str) else None
    # http.client quotes a refused header value in its error, so the value is
    # checked here and never named.
    for what, text in (("access token or key", token), ("org id", org_id)):
        if text is not None and not HEADER_SAFE.fullmatch(text):
            raise GoMeterError(
                "the 'opencode' credential in %s has an %s that is not "
                "printable ASCII without spaces" % (path, what))
    return Credential(token, org_id)


def _digits(meter, key, where):
    text = meter.get(key)
    if not isinstance(text, str) or not re.fullmatch(r"[0-9]+", text):
        raise GoMeterError(
            "Go status: %s.%s is missing or not a string of digits"
            % (where, key))
    return int(text)


def _time(obj, key, where, nullable=False):
    text = obj.get(key)
    if text is None and nullable:
        return None
    try:
        when = datetime.datetime.fromisoformat(text.replace("Z", "+00:00"))
    except (AttributeError, ValueError):
        raise GoMeterError(
            "Go status: %s.%s is not a time" % (where, key)) from None
    if when.tzinfo is None:
        raise GoMeterError(
            "Go status: %s.%s has no time zone" % (where, key))
    return when


def _window(name, meter, period_start):
    where = "access.meters." + name
    if not isinstance(meter, dict):
        raise GoMeterError("Go status: %s is not an object" % where)
    used = _digits(meter, "usedMicroCents", where)
    limit = _digits(meter, "limitMicroCents", where)
    if limit == 0:
        raise GoMeterError(
            "Go status: %s.limitMicroCents must be positive" % where)
    # A five-hour window begins at its first use, so until then it has no
    # times (the investigation, "Response schema"). The month has no start of
    # its own: the billing period's is it.
    nullable = name == "fiveHour"
    resets = _time(meter, "resetsAt", where, nullable)
    if nullable and resets is None and used >= limit:
        raise GoMeterError(
            "Go status: %s.resetsAt is null but the window is used up" % where)
    if name == "month":
        starts = period_start
    else:
        starts = _time(meter, "startsAt", where, nullable)
    return Window(name, used, limit, starts, resets)


def parse_status(text):
    """The GoStatus in the response body `text`; any other shape raises."""
    try:
        status = json.loads(text)
    except ValueError:
        raise GoMeterError("Go status: the response is not JSON") from None
    if status is None:
        raise GoMeterError("no Go subscription (the response is null)")
    if not isinstance(status, dict):
        raise GoMeterError("Go status: the response is not a JSON object")
    access = status.get("access")
    if access is None:
        raise GoMeterError("no Go subscription (access is null)")
    if not isinstance(access, dict):
        raise GoMeterError("Go status: access is not an object")
    period_start = _time(access, "startsAt", "access")
    meters = access.get("meters")
    if not isinstance(meters, dict):
        raise GoMeterError("Go status: access.meters is not an object")
    windows = {}
    for name in WINDOWS:
        if name not in meters:
            raise GoMeterError(
                "Go status: access.meters.%s is missing" % name)
        windows[name] = _window(name, meters[name], period_start)
    return GoStatus(windows)


class _RefuseRedirects(urllib.request.HTTPRedirectHandler):
    """urllib's default handler sends Authorization and x-org-id to the
    Location, including an http one; a 3xx is an HTTPError here instead."""

    def redirect_request(self, *args, **kwargs):
        return None


def make_opener(*handlers):
    """An opener that follows no redirect; `handlers` are added to it."""
    return urllib.request.build_opener(_RefuseRedirects, *handlers)


def fetch_status(credential, urlopen=None):
    """The body of GET STATUS_URL, authenticated as OpenCode is."""
    headers = {
        "Authorization": "Bearer " + credential.token,
        "Accept": "application/json",
        "User-Agent": USER_AGENT,
    }
    if credential.org_id is not None:
        headers["x-org-id"] = credential.org_id
    request = urllib.request.Request(STATUS_URL, headers=headers)
    urlopen = urlopen or make_opener().open
    # The errors below name the status or the transport's reason, never the
    # request: it holds the token.
    try:
        with urlopen(request, timeout=TIMEOUT_S) as response:
            return response.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as e:
        # The token read from the database may be stale; this module never
        # refreshes it.
        hint = (" (OpenCode refreshes its token when it runs)"
                if e.code == 401 else "")
        raise GoMeterError("Go status: HTTP %d%s" % (e.code, hint)) from None
    except urllib.error.URLError as e:
        raise GoMeterError(
            "Go status: cannot reach opencode.ai: %s" % e.reason) from None
    except (OSError, http.client.HTTPException) as e:
        raise GoMeterError("Go status: %s" % e) from None
    except ValueError:
        # http.client.putheader quotes the refused value, token included.
        raise GoMeterError(
            "Go status: the credential is not a valid header value"
        ) from None


def read_status(path, urlopen=None):
    """The GoStatus now, with the credential from the database at `path`."""
    return parse_status(fetch_status(read_credential(path), urlopen))


def format_windows(status):
    lines = []
    for name in WINDOWS:
        window = status.windows[name]
        resets = ("resets " + window.resets.astimezone(
            datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
                  if window.resets else "not started")
        lines.append("%-9s %5.1f%% used  %s" % (
            WINDOW_LABELS[name], window.percent, resets))
    return lines


def main(argv, stdout=None, stderr=None, urlopen=None, environ=None):
    """Prints the windows; returns the exit code."""
    out = stdout or sys.stdout
    err = stderr or sys.stderr
    environ = os.environ if environ is None else environ
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument(
        "--db", help="OpenCode's database (default: under $HOME)")
    try:
        args = parser.parse_args(argv)
    except SystemExit as e:
        return e.code
    path = args.db or db_path(environ.get("HOME", "/"))
    try:
        status = read_status(path, urlopen)
    except GoMeterError as e:
        err.write("opencode_go: %s\n" % e)
        return 1
    out.write("\n".join(format_windows(status)) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
