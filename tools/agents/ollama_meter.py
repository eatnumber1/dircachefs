# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Reads the Ollama Pro included allowance (a perishable monthly credit).

Ollama's API docs (docs.ollama.com/cloud) give no balance endpoint; this one
was found on 2026-11-04 by probing and is read as the live reply shows it:
GET https://ollama.com/api/balance with the account's key as a bearer answers
`{"included": {"balance_usd", "allowance_usd", "period": {"from", "until"}},
"purchased": {"balance_usd"}}`. The percent used is the spent share of the
included allowance, and the reset is the period's end (the subscription-day
boundary). GET /api/usage (7 days of request and token counts per day) is
not read: the meter needs only the spent share and the reset, which the
balance gives. Its `usage_usd` read 0 while the plan was untouched, which is
all the probing showed.

The key is in ~/.config/opencode/ollama.key, one line. It is sent as a bearer
and never appears in a message, error or output of this module.

Run `python3 -I tools/agents/ollama_meter.py` to print the window, one line
with the label, the percent used and the reset; the spacing is this
module's own.
"""

import argparse
import contextlib
import datetime
import http.client
import json
import os
import re
import sys
import urllib.request

URL = "https://ollama.com/api/balance"
# Bounds a request that cannot say it is stuck (docs/rules/style/no-timers.md,
# rule-no-timers). A socket timeout applies to each blocking read, so it caps
# a stalled reply but not one that trickles; the child's bound in
# dashboard_lanes.py caps a trickle. 15 s is the literal of the other meters
# (opencode_go.py, console_balance.py). It is a bound on waiting, not a
# measurement; russ approved 2026-11-05 (F485: one timeout per external call,
# no retry).
TIMEOUT_S = 15
USER_AGENT = "dcfs-ollama-meter/1"
KEY_FILE = "~/.config/opencode/ollama.key"
# The key's format is not documented; accept one printable ASCII token.
KEY_RE = re.compile(r"[!-~]+")
# The period end as the live reply gives it.
RESET_RE = re.compile(r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ")


class OllamaMeterError(Exception):
    """The meter could not be read; the message is ready to print."""


def load_key(path):
    """The key in the file, refusing a malformed one without naming it."""
    try:
        with open(path, encoding="utf-8") as f:
            text = f.read()
    except (OSError, UnicodeDecodeError) as e:
        raise OllamaMeterError(
            "cannot read %s: %s" % (path, type(e).__name__)) from None
    key = text.rstrip("\n")
    if not KEY_RE.fullmatch(key):
        raise OllamaMeterError("%s: not one line holding a key" % path)
    return key


def number(value, what):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise OllamaMeterError("%s is not a number" % what)
    return value


def parse_balance(text):
    """(percent used, reset) from the reply body `text`."""
    try:
        included = json.loads(text)["included"]
        balance = number(included["balance_usd"], "balance_usd")
        allowance = number(included["allowance_usd"], "allowance_usd")
        until = included["period"]["until"]
    except OllamaMeterError:
        raise
    except (ValueError, TypeError, KeyError):
        raise OllamaMeterError(
            "the reply is not of the expected shape") from None
    if allowance <= 0:
        raise OllamaMeterError("allowance_usd is not positive")
    if not 0 <= balance <= allowance:
        raise OllamaMeterError("balance_usd is outside 0 to allowance_usd")
    if not isinstance(until, str) or not RESET_RE.fullmatch(until):
        raise OllamaMeterError("period.until is not a UTC time")
    try:
        datetime.datetime.strptime(until, "%Y-%m-%dT%H:%M:%SZ")
    except ValueError:
        raise OllamaMeterError("period.until is not a UTC time") from None
    return (100.0 * (allowance - balance) / allowance, until)


def read_status(key_file, opener=urllib.request.urlopen):
    """(percent used, reset) of the allowance. `opener` is urlopen's."""
    key = load_key(key_file)
    request = urllib.request.Request(
        URL, headers={"Authorization": "Bearer " + key,
                      "User-Agent": USER_AGENT})
    try:
        with opener(request, timeout=TIMEOUT_S) as response:
            text = response.read().decode()
    # Names the type only: the request carries the key.
    except (OSError, http.client.HTTPException, ValueError) as e:
        raise OllamaMeterError(
            "request failed: %s" % type(e).__name__) from None
    return parse_balance(text)


def main(argv, key=None, opener=urllib.request.urlopen,
         stdout=sys.stdout, stderr=sys.stderr):
    parser = argparse.ArgumentParser(
        prog="ollama_meter", description=__doc__.split("\n")[0])
    try:
        with contextlib.redirect_stdout(stdout), \
                contextlib.redirect_stderr(stderr):
            parser.parse_args(argv)
    except SystemExit as e:
        return e.code
    try:
        used, resets = read_status(key or os.path.expanduser(KEY_FILE), opener)
    except OllamaMeterError as e:
        stderr.write("ollama_meter: %s\n" % e)
        return 1
    stdout.write("month  %.1f%% used  resets %s\n" % (used, resets))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
