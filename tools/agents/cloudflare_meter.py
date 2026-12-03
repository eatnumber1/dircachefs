# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Reads how many Workers AI neurons today's UTC day has used.

The free allowance is 10,000 neurons a day, reset at 00:00 UTC (Cloudflare,
developers.cloudflare.com/workers-ai/platform/pricing/). The pricing page
names only the dashboard as a way to read usage; the GraphQL Analytics API
(developers.cloudflare.com/analytics/graphql-api/, POST to
https://api.cloudflare.com/client/v4/graphql, token permission Account >
Account Analytics > Read) exposes it through schema introspection, not the
docs: account.aiInferenceAdaptiveGroups has `sum { totalNeurons }` and
`dimensions { date }` (introspected live on 2026-11-02, which also returned
the day's neurons).

The token and the account id are in ~/.config/dcfs/cloudflare.toml as
`token` and `account_id`. The token is sent as a bearer and never appears in a
message, error or output of this module.

Run `python3 -I tools/agents/cloudflare_meter.py` to print the window.
"""

import dataclasses
import datetime
import json
import os
import re
import sys
import tomllib
import urllib.request

URL = "https://api.cloudflare.com/client/v4/graphql"
ALLOWANCE = 10000
# Bounds a request that cannot say it is stuck: a bound on waiting, not a
# measurement; russ approved 2026-11-05 (F485: one timeout per external call,
# no retry).
TIMEOUT_S = 15
USER_AGENT = "dcfs-cloudflare-meter/1"
CONFIG = "~/.config/dcfs/cloudflare.toml"
TOKEN_RE = re.compile(r"cfat_[A-Za-z0-9]+")
ACCOUNT_RE = re.compile(r"[0-9a-f]{32}")


class CloudflareMeterError(Exception):
    """The meter could not be read; the message is ready to print."""


@dataclasses.dataclass(frozen=True)
class Status:
    used: float
    limit: int
    resets: str

    @property
    def percent(self):
        return min(100.0, self.used / self.limit * 100)


def load_config(path):
    """(token, account_id) from the TOML file, refusing a malformed one."""
    try:
        with open(path, "rb") as f:
            cfg = tomllib.load(f)
    except (OSError, tomllib.TOMLDecodeError) as e:
        raise CloudflareMeterError(
            "cannot read %s: %s" % (path, type(e).__name__)) from None
    token, account = cfg.get("token"), cfg.get("account_id")
    # The values are never named: one of them is a secret.
    if not isinstance(token, str) or not TOKEN_RE.fullmatch(token):
        raise CloudflareMeterError(
            "%s: token is missing or is not a cfat_ token" % path)
    if not isinstance(account, str) or not ACCOUNT_RE.fullmatch(account):
        raise CloudflareMeterError(
            "%s: account_id is missing or is not 32 hex digits" % path)
    return token, account


def query(account, day):
    return (
        '{viewer{accounts(filter:{accountTag:"%s"}){'
        'aiInferenceAdaptiveGroups(limit:10,filter:{date_geq:"%s"})'
        '{sum{totalNeurons}}}}}' % (account, day))


def parse_neurons(text):
    """The neurons in the response body `text`; any other shape raises."""
    try:
        reply = json.loads(text)
        if reply.get("errors"):
            raise CloudflareMeterError("GraphQL reported errors")
        accounts = reply["data"]["viewer"]["accounts"]
        if len(accounts) != 1:
            raise CloudflareMeterError("GraphQL returned no one account")
        groups = accounts[0]["aiInferenceAdaptiveGroups"]
        total = 0.0
        for group in groups:
            value = group["sum"]["totalNeurons"]
            if isinstance(value, bool) or not isinstance(value, (int, float)):
                raise CloudflareMeterError("totalNeurons is not a number")
            total += value
        return total
    except CloudflareMeterError:
        raise
    except (ValueError, TypeError, KeyError, AttributeError):
        raise CloudflareMeterError(
            "the GraphQL reply is not of the expected shape") from None


def read_status(config, now, opener=urllib.request.urlopen):
    """Today's (UTC) Status. `opener` is urlopen's signature."""
    token, account = load_config(config)
    day = now.astimezone(datetime.timezone.utc).date()
    request = urllib.request.Request(
        URL,
        data=json.dumps({"query": query(account, day.isoformat())}).encode(),
        headers={"Authorization": "Bearer " + token,
                 "Content-Type": "application/json",
                 "User-Agent": USER_AGENT})
    try:
        with opener(request, timeout=TIMEOUT_S) as response:
            text = response.read().decode()
    except Exception as e:  # noqa: BLE001 - the message must not echo it
        raise CloudflareMeterError(
            "request failed: %s" % type(e).__name__) from None
    resets = (day + datetime.timedelta(days=1)).isoformat() + "T00:00:00Z"
    return Status(parse_neurons(text), ALLOWANCE, resets)


def main(argv, config=None, now=None, opener=urllib.request.urlopen,
         stdout=sys.stdout, stderr=sys.stderr):
    if argv:
        stderr.write("usage: cloudflare_meter (no arguments)\n")
        return 2
    config = config or os.path.expanduser(CONFIG)
    now = now or datetime.datetime.now(datetime.timezone.utc)
    try:
        status = read_status(config, now, opener)
    except CloudflareMeterError as e:
        stderr.write("cloudflare_meter: %s\n" % e)
        return 1
    stdout.write("daily  %.1f%% used  resets %s\n"
                 % (status.percent, status.resets))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
