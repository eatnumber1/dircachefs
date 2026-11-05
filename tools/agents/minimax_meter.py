# SPDX-License-Identifier: MIT
"""Reads the MiniMax M Plan (Token Plan) usage windows.

MiniMax's FAQ names the endpoint (platform.minimax.io/docs/coding-plan/faq,
"Method 3"): GET https://www.minimax.io/v1/token_plan/remains with the plan's
key as a bearer. The docs give no reply schema; the shape below was read from
a live reply on 2026-11-04: `model_remains` is a list with one `general`
entry for the plan, holding `end_time` and `current_interval_remaining_percent`
for the 5-hour window and `weekly_end_time` and
`current_weekly_remaining_percent` for the 7-day window (times are epoch
milliseconds). The count fields (`current_interval_total_count` and the
others) read 0 on the live reply, so the percents are the measure.

The key is in ~/.config/opencode/minimax.key, one line. It is sent as a bearer
and never appears in a message, error or output of this module.

Run `python3 -I tools/agents/minimax_meter.py` to print the windows, two lines
in the shape of opencode_go.py's.
"""

import datetime
import json
import os
import re
import sys
import urllib.request

URL = "https://www.minimax.io/v1/token_plan/remains"
# Bounds a request that cannot say it is stuck (docs/rules/style/no-timers.md,
# rule-no-timers). The same bound as opencode_go.py; the live read on
# 2026-11-04 answered in 0.5 s. The 15 s is a bound on waiting, not a
# measurement; russ approved 2026-11-05 (F485: one timeout per external call,
# no retry).
TIMEOUT_S = 15
USER_AGENT = "dcfs-minimax-meter/1"
KEY_FILE = "~/.config/opencode/minimax.key"
# The plan's key starts sk-cp- (platform.minimax.io/docs/m-plan/minimax-cli.md).
KEY_RE = re.compile(r"sk-cp-[A-Za-z0-9_-]+")
PLAN_ENTRY = "general"
# window -> (percent field, end-time field) of the plan's entry.
WINDOWS = {
    "five-hour": ("current_interval_remaining_percent", "end_time"),
    "week": ("current_weekly_remaining_percent", "weekly_end_time"),
}


class MiniMaxMeterError(Exception):
    """The meter could not be read; the message is ready to print."""


def load_key(path):
    """The key in the file, refusing a malformed one without naming it."""
    try:
        with open(path, encoding="utf-8") as f:
            text = f.read()
    except (OSError, UnicodeDecodeError) as e:
        raise MiniMaxMeterError(
            "cannot read %s: %s" % (path, type(e).__name__)) from None
    key = text.rstrip("\n")
    if not KEY_RE.fullmatch(key):
        raise MiniMaxMeterError(
            "%s: not one line holding an sk-cp- key" % path)
    return key


def iso_utc(millis):
    when = datetime.datetime.fromtimestamp(
        millis // 1000, datetime.timezone.utc)
    return when.strftime("%Y-%m-%dT%H:%M:%SZ")


def number(value, what):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise MiniMaxMeterError("%s is not a number" % what)
    return value


def parse_windows(text):
    """{window: (percent used, reset)} from the reply body `text`."""
    try:
        reply = json.loads(text)
        code = reply["base_resp"]["status_code"]
        if code != 0:
            raise MiniMaxMeterError("the reply's status_code is %r" % code)
        entries = [e for e in reply["model_remains"]
                   if e["model_name"] == PLAN_ENTRY]
        if len(entries) != 1:
            raise MiniMaxMeterError(
                "the reply has no one %r entry" % PLAN_ENTRY)
        windows = {}
        for name, (percent_field, end_field) in WINDOWS.items():
            remaining = number(entries[0][percent_field], percent_field)
            if not 0 <= remaining <= 100:
                raise MiniMaxMeterError(
                    "%s is outside 0 to 100" % percent_field)
            end = number(entries[0][end_field], end_field)
            windows[name] = (float(100 - remaining), iso_utc(int(end)))
        return windows
    except MiniMaxMeterError:
        raise
    # OverflowError and OSError: an end time beyond the platform's range, or
    # an infinite one (JSON 1e400).
    except (ValueError, TypeError, KeyError, OverflowError, OSError):
        raise MiniMaxMeterError(
            "the reply is not of the expected shape") from None


def read_status(key_file, opener=urllib.request.urlopen):
    """The windows of the plan. `opener` is urlopen's signature."""
    key = load_key(key_file)
    request = urllib.request.Request(
        URL, headers={"Authorization": "Bearer " + key,
                      "Content-Type": "application/json",
                      "User-Agent": USER_AGENT})
    try:
        with opener(request, timeout=TIMEOUT_S) as response:
            text = response.read().decode()
    except Exception as e:  # noqa: BLE001 - the message must not echo it
        raise MiniMaxMeterError(
            "request failed: %s" % type(e).__name__) from None
    return parse_windows(text)


def main(argv, key=None, opener=urllib.request.urlopen,
         stdout=sys.stdout, stderr=sys.stderr):
    if argv == ["--help"]:
        stdout.write("usage: minimax_meter (no arguments)\n")
        return 0
    if argv:
        stderr.write("usage: minimax_meter (no arguments)\n")
        return 2
    try:
        windows = read_status(key or os.path.expanduser(KEY_FILE), opener)
    except MiniMaxMeterError as e:
        stderr.write("minimax_meter: %s\n" % e)
        return 1
    for name, (used, resets) in windows.items():
        stdout.write("%s  %.1f%% used  resets %s\n" % (name, used, resets))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
