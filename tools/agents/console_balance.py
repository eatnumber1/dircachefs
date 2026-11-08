# SPDX-License-Identifier: MIT
"""Reads the Anthropic API credit balance from the Console's billing page,
with the cookies of russ's own browser session (plan step F633).

    console_balance.py read [--cookies FILE] [--record [--ledger FILE]]

The Admin API is unavailable on an individual account (legacy reports answer
403, the analytics API 404; Main, 2026-11-07), so the balance is read the way
the page reads it. russ installs his cookies himself (his ruling, 2026-11-07:
"Make a tool that I can put my cookies in to read it"):

- ~/.config/dcfs/anthropic-console.cookies, mode 600 (a file others can read
  is refused): either the value of the request's Cookie header on one line
  (`name=value; name2=value2`, with or without a leading `Cookie: `), or a
  Netscape cookies.txt, of which the cookies for console.anthropic.com and
  platform.claude.com are kept.

The endpoint is the one the billing page itself requests (found in the page's
JS bundle, 2026-11-07): GET /api/organizations/<org>/prepaid/credits on
platform.claude.com, where <org> is the `lastActiveOrg` cookie. Its reply
lists `promo_tranches` (the perishable credit that subscriptions grant, with
`expires_at`) apart from `tranches` and `amount_without_scoped_credits`
(the purchased balance). The pool is the promotional credit; the purchased
balance is recorded beside it and never spent toward (russ's standing rule).

--record also writes the credit's window (the tranche's `granted_at` to its
`expires_at`) and the reading itself beside the API credit ledger
(api_credit.record_reading), which every reader of the ledger and the
forwarder need: the Console is the authority for what is left, and the
forwarder admits against the latest reading less what the ledger records
since it (api_credit.remaining_micro). The reading counts the usage up to
the moment it was fetched. Only --record and `audit` write the window.

The cookies are read from the file at each use and appear in no output, log
or error. An expired session (a 401 or 403, a redirect to the login page, or
an HTML reply) is printed as SESSION EXPIRED and exits 2; the reading is never
carried forward as stale (F615).
"""

import argparse
import contextlib
import datetime
import http.client
import json
import os
import re
import stat
import sys
import urllib.error
import urllib.request

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import api_audit  # noqa: E402
import api_credit  # noqa: E402

COOKIES = "~/.config/dcfs/anthropic-console.cookies"
URL = "https://platform.claude.com/api/organizations/%s/prepaid/credits"
ORG_RE = re.compile(r"[0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12}")
HOSTS = ("console.anthropic.com", "platform.claude.com")
# Bounds a request that cannot say it is stuck (docs/rules/style/no-timers.md,
# rule-no-timers); the literal of the other meters (ollama_meter.py,
# minimax_meter.py). It is a bound on waiting, not a measurement; russ
# approved 2026-11-05 (F485: one timeout per external call, no retry).
TIMEOUT_S = 15
RESET_RE = re.compile(r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ")
# The grant time as the live reply gives it, with a fraction of a second.
GRANT_RE = re.compile(r"(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d)(\.\d+)?Z")
USER_AGENT = "dcfs-console-balance/1"


class BalanceError(Exception):
    """The balance could not be read; the message is ready to print."""


class SessionExpired(BalanceError):
    """The Console no longer accepts the cookies."""


def load_cookies(path):
    """The Cookie header value in the file at `path`."""
    try:
        mode = stat.S_IMODE(os.stat(path).st_mode)
        with open(path, encoding="utf-8") as f:
            lines = f.read().splitlines()
    except (OSError, UnicodeDecodeError) as e:
        raise BalanceError(
            "cannot read %s: %s" % (path, type(e).__name__)) from None
    if mode & 0o077:
        raise BalanceError(
            "%s has mode %o; make it 600 (chmod 600)" % (path, mode))
    pairs = []
    for line in lines:
        fields = line.split("\t")
        if len(fields) == 7:
            domain = fields[0].removeprefix("#HttpOnly_").lstrip(".")
            if any(h == domain or h.endswith("." + domain) for h in HOSTS):
                pairs.append("%s=%s" % (fields[5], fields[6]))
    if pairs:
        return "; ".join(pairs)
    for line in lines:
        text = line.strip()
        text = text.removeprefix("Cookie:").strip()
        if text and not text.startswith("#") and "=" in text:
            return text
    raise BalanceError("%s holds no cookies" % path)


def fetch(url, cookies, opener=urllib.request.urlopen):
    """The reply body of `url`, sent with `cookies`."""
    request = urllib.request.Request(
        url, headers={"Cookie": cookies, "User-Agent": USER_AGENT,
                      "Accept": "application/json"})
    try:
        with opener(request, timeout=TIMEOUT_S) as response:
            final = getattr(response, "url", url)
            kind = response.headers.get("Content-Type", "")
            text = response.read().decode()
    except urllib.error.HTTPError as e:
        if e.code in (401, 403):
            raise SessionExpired(
                "the Console answered %d" % e.code) from None
        raise BalanceError("the Console answered %d" % e.code) from None
    # Names the type only: the request carries the cookies.
    except (OSError, http.client.HTTPException, ValueError) as e:
        raise BalanceError(
            "request failed: %s" % type(e).__name__) from None
    if "login" in final.split("?")[0] or "json" not in kind:
        raise SessionExpired("the Console answered with its login page")
    return text


def org_of(cookies):
    """The organization id in the `lastActiveOrg` cookie of `cookies`."""
    for pair in cookies.split(";"):
        name, _, value = pair.strip().partition("=")
        if name == "lastActiveOrg" and ORG_RE.fullmatch(value):
            return value
    raise BalanceError("the cookies hold no lastActiveOrg")


def usd(minor, what):
    if isinstance(minor, bool) or not isinstance(minor, int) or minor < 0:
        raise BalanceError("%s is not an amount in cents" % what)
    return minor / 100.0


def parse_balance(text):
    """The reading in the body `text`: a dict with the promotional credit's
    percent used, dollars left and granted, its expiry, and the purchased
    balance in dollars. The perishable credit is the promo tranches that
    expire first."""
    try:
        body = json.loads(text)
        tranches = body["promo_tranches"]
        purchased = usd(body["amount_without_scoped_credits"], "purchased")
        first = min(t["expires_at"] for t in tranches)
        if not isinstance(first, str):
            raise TypeError("expires_at is not a string")
        soon = [t for t in tranches if t["expires_at"] == first]
        left = sum(usd(t["remaining_amount_minor_units"], "remaining")
                   for t in soon)
        left_minor = sum(t["remaining_amount_minor_units"] for t in soon)
        granted = sum(usd(t["granted_amount_minor_units"], "granted")
                      for t in soon)
        grant = GRANT_RE.fullmatch(min(t["granted_at"] for t in soon))
    except BalanceError:
        raise
    except (ValueError, TypeError, KeyError, AttributeError):
        raise BalanceError(
            "the reply is not of the expected shape") from None
    if granted <= 0 or left > granted:
        raise BalanceError("the promotional amounts do not add up")
    if not RESET_RE.fullmatch(first):
        raise BalanceError("expires_at is not a UTC time")
    try:
        granted_at = (None if grant is None
                      else api_credit.parse_time(grant.group(1) + "Z"))
        expires = api_credit.parse_time(first)
    except ValueError:
        raise BalanceError("a time of the reply is not a date") from None
    if granted_at is None or granted_at >= expires:
        raise BalanceError("granted_at is not a UTC time before expires_at")
    return {"used_pct": 100.0 * (granted - left) / granted, "left": left,
            "left_micro": left_minor * 10_000, "granted": granted,
            "granted_at": grant.group(1) + "Z", "resets": first,
            "purchased": purchased}


def audit_ledger(ledger, cookies=COOKIES, opener=urllib.request.urlopen,
                 now=None):
    """Reads the Console and audits the ledger against it (api_audit.audit).
    Returns (code, text): 0 for a baseline, a match, a wait for the Console
    or an older reading; 3 when the route is poisoned; 2 for an expired
    session and 1 for any other failed read, both of which count the run as
    unaudited (api_audit.note_unaudited)."""
    when = now or datetime.datetime.now(datetime.timezone.utc)
    try:
        jar = load_cookies(os.path.expanduser(cookies))
        reading = parse_balance(fetch(URL % org_of(jar), jar, opener))
    except (SessionExpired, BalanceError) as e:
        if isinstance(e, SessionExpired):
            code, text = 2, ("console_balance: SESSION EXPIRED (%s): russ "
                             "must reinstall his cookies; the run is "
                             "unaudited" % e)
        else:
            code, text = 1, "console_balance: %s; the run is unaudited" % e
        try:
            api_audit.note_unaudited(ledger)
        except (api_credit.CreditError, OSError) as e2:
            text += " (and cannot count it: %s)" % e2
        return code, text
    try:
        # The reading first: what admission reads is the Console's, whatever
        # the audit finds.
        api_credit.record_reading(
            ledger, api_credit.parse_time(reading["granted_at"]),
            api_credit.parse_time(reading["resets"]),
            reading["left_micro"], when, round(reading["granted"] * 1e6))
        verdict = api_audit.audit(
            ledger, api_credit.parse_time(reading["granted_at"]),
            api_credit.parse_time(reading["resets"]),
            reading["left_micro"], when)
    except (api_credit.CreditError, OSError) as e:
        return 1, "console_balance: cannot audit: %s" % e
    text = "audit %s: %s" % (verdict.status, verdict.text)
    return (3 if verdict.status == "poisoned" else 0), text


def main(argv, opener=urllib.request.urlopen, stdout=sys.stdout,
         stderr=sys.stderr, now=None):
    parser = argparse.ArgumentParser(
        prog="console_balance", description=__doc__.split("\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    read = sub.add_parser("read")
    read.add_argument("--cookies", default=COOKIES)
    read.add_argument(
        "--record", action="store_true",
        help="record the credit's window and the reading beside the ledger: "
             "what the forwarder admits against")
    read.add_argument("--ledger", default=api_credit.LEDGER)
    audit = sub.add_parser(
        "audit", help="compare the Console's drop with the ledger's cost "
                      "since the last audit (api_audit.py)")
    audit.add_argument("--cookies", default=COOKIES)
    audit.add_argument("--ledger", default=api_credit.LEDGER)
    try:
        with contextlib.redirect_stdout(stdout), \
                contextlib.redirect_stderr(stderr):
            args = parser.parse_args(argv)
    except SystemExit as e:
        return e.code
    if args.command == "audit":
        code, text = audit_ledger(
            os.path.expanduser(args.ledger), args.cookies, opener, now)
        (stdout if code == 0 else stderr).write(text + "\n")
        return code
    try:
        cookies = load_cookies(os.path.expanduser(args.cookies))
        reading = parse_balance(
            fetch(URL % org_of(cookies), cookies, opener))
    except SessionExpired as e:
        stderr.write("console_balance: SESSION EXPIRED (%s): russ must "
                     "reinstall his cookies; no reading\n" % e)
        return 2
    except BalanceError as e:
        stderr.write("console_balance: %s\n" % e)
        return 1
    when = now or datetime.datetime.now(datetime.timezone.utc)
    recorded = ""
    if args.record:
        ledger = os.path.expanduser(args.ledger)
        try:
            # The window and the reading land together or not at all
            # (record_reading).
            api_credit.record_reading(
                ledger, api_credit.parse_time(reading["granted_at"]),
                api_credit.parse_time(reading["resets"]),
                reading["left_micro"], when,
                round(reading["granted"] * 1e6))
        except (api_credit.CreditError, OSError) as e:
            stderr.write("console_balance: cannot record: %s\n" % e)
            return 1
        recorded = "; recorded"
    stdout.write("month  %.1f%% used  resets %s\n"
                 % (reading["used_pct"], reading["resets"]))
    stdout.write(
        "promotional $%.2f left of $%.2f; purchased $%.2f (recorded, never "
        "spent toward); source Console prepaid/credits, read %s\n"
        % (reading["left"], reading["granted"], reading["purchased"],
           when.strftime("%Y-%m-%dT%H:%M:%SZ")))
    stdout.write("window %s to %s%s\n" % (
        reading["granted_at"], reading["resets"], recorded))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
