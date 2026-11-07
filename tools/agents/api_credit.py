# SPDX-License-Identifier: MIT
"""The monthly Anthropic API credit: what our own API runs have spent of it.

The credit renews on the 7th of each month at 00:00 UTC (russ, 2026-11-07;
the hour is an assumption until the Console shows it) and what is left at
the renewal is lost. The account's own cost report needs an admin key,
which this machine does not have (the standard key's reply to
/v1/organizations/cost_report is 401, Main 2026-11-07), so the spend is the
cost that each of our API runs reported (foreman's claude result event,
`total_cost_usd`), kept in a ledger with one JSON row per run. It covers
only the calls foreman makes: spend by anything else on the account is not
in it. When an admin key appears, the reader switches to the cost report.

    api_credit.py record --model M --cost-usd C --run R
    api_credit.py read [--credit-usd 200]

`read` prints one line like the other meters: `month  25.0% used  resets
2026-12-07T00:00:00Z`. A ledger row that is not a cost is no answer: the
reader exits 1 and says so (docs/rules/process/fail-no-answer.md).
"""

import argparse
import contextlib
import datetime
import json
import os
import sys

UTC = datetime.timezone.utc
LEDGER = "~/.cache/dcfs/anthropic_api_ledger.jsonl"
# The credit's size in dollars (russ, 2026-11-07).
CREDIT_USD = 200.0
RENEWAL_DAY = 7
TIME_FORMAT = "%Y-%m-%dT%H:%M:%SZ"


class CreditError(Exception):
    """The spend could not be read; the message is ready to print."""


def parse_time(text):
    return datetime.datetime.strptime(text, TIME_FORMAT).replace(tzinfo=UTC)


def format_time(when):
    return when.strftime(TIME_FORMAT)


def renewal(year, month):
    """The renewal at the start of `month` of `year`, with the month
    counted past 12 rolling into the next year."""
    year += (month - 1) // 12
    month = (month - 1) % 12 + 1
    return datetime.datetime(year, month, RENEWAL_DAY, tzinfo=UTC)


def period(now):
    """(start, end) of the credit period that holds `now`: from the latest
    renewal at or before it to the next."""
    this = renewal(now.year, now.month)
    if now >= this:
        return this, renewal(now.year, now.month + 1)
    return renewal(now.year, now.month - 1), this


def read_rows(path):
    """The rows of the ledger as (time, cost) pairs."""
    try:
        with open(path, encoding="utf-8") as f:
            lines = f.readlines()
    except FileNotFoundError:
        return []
    except (OSError, UnicodeDecodeError) as e:
        raise CreditError(
            "cannot read %s: %s" % (path, type(e).__name__)) from None
    rows = []
    for number, line in enumerate(lines, 1):
        try:
            row = json.loads(line)
            cost = row["cost_usd"]
            when = parse_time(row["when"])
        except (ValueError, TypeError, KeyError):
            raise CreditError(
                "%s line %d is not a cost row" % (path, number)) from None
        if isinstance(cost, bool) or not isinstance(cost, (int, float)) \
                or cost < 0:
            raise CreditError(
                "%s line %d: cost_usd is not a number of dollars"
                % (path, number))
        rows.append((when, float(cost)))
    return rows


def spent(path, start, end):
    """Dollars the ledger records from `start` up to `end`."""
    return sum(cost for when, cost in read_rows(path)
               if start <= when < end)


def record(path, when, model, cost_usd, run):
    """Appends one run's cost to the ledger."""
    row = {"when": format_time(when), "model": model,
           "cost_usd": cost_usd, "run": run}
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    line = (json.dumps(row, sort_keys=True) + "\n").encode()
    # One write on an O_APPEND descriptor: concurrent runs do not interleave.
    fd = os.open(path, os.O_WRONLY | os.O_APPEND | os.O_CREAT, 0o644)
    try:
        os.write(fd, line)
    finally:
        os.close(fd)


def main(argv, stdout=sys.stdout, stderr=sys.stderr):
    parser = argparse.ArgumentParser(
        prog="api_credit", description=__doc__.split("\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    for name in ("read", "record"):
        command = sub.add_parser(name)
        command.add_argument("--ledger", default=LEDGER)
        command.add_argument("--now", help="a UTC time, for tests")
    sub.choices["read"].add_argument(
        "--credit-usd", type=float, default=CREDIT_USD)
    sub.choices["record"].add_argument("--model", required=True)
    sub.choices["record"].add_argument(
        "--cost-usd", type=float, required=True)
    sub.choices["record"].add_argument("--run", required=True)
    try:
        with contextlib.redirect_stdout(stdout), \
                contextlib.redirect_stderr(stderr):
            args = parser.parse_args(argv)
    except SystemExit as e:
        return e.code
    now = (parse_time(args.now) if args.now
           else datetime.datetime.now(UTC))
    ledger = os.path.expanduser(args.ledger)
    try:
        if args.command == "record":
            if args.cost_usd < 0:
                raise CreditError("cost_usd is negative")
            record(ledger, now, args.model, args.cost_usd, args.run)
            return 0
        start, end = period(now)
        used = spent(ledger, start, end)
    except CreditError as e:
        stderr.write("api_credit: %s\n" % e)
        return 1
    stdout.write("month  %.1f%% used  resets %s\n"
                 % (100.0 * used / args.credit_usd, format_time(end)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
