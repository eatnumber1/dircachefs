# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""What each role and model costs and delivers, measured from the ledger.

    cost_model.py data [--since T] [--until T] [--json]
    cost_model.py price [--days N] [--state FILE] [--json]
    cost_model.py plan [--days N] [--state FILE] [--json]
    cost_model.py reserve POOL [--days N] [--state FILE] [--json]

`data` is the cost per role and model (cost_data.build), `price` what one more
unit of use costs in each pool now (pool_price.py) and `plan` each weekly pool
with its reserve, its spend forecast and its price to the reset, how busy the
free pools were and each role's pick (cost_data.plan; the dashboard charts
it). `reserve` is what a
weekly pool keeps for deciding reviews until its reset and what is free to
spend (cost_reserve.py); its exit status is 0 where any job may spend, 10
where only deciding reviews may and 11 where nothing may. The JSON is the input
of the model chain's cost-aware pick; the text is the table. This module
finds the inputs: the ledger, the plan's files, foreman's runs, the meters
(dashboard.week_readings), the commits on main and the dashboard's state.
See README.md in this directory.
"""

import argparse
import dataclasses
import datetime
import json
import os
import sys

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cost_data  # noqa: E402
import cost_reserve  # noqa: E402
import dashboard  # noqa: E402
import dashboard_base as base  # noqa: E402
import harness_report  # noqa: E402
import model_chain  # noqa: E402
import opencode_go  # noqa: E402
import pool_price  # noqa: E402
import quota_share  # noqa: E402
import review_findings  # noqa: E402

EXIT_USAGE = 2


def merged_steps(root, ledger):
    """The steps the ledger marks merged and those with a commit on main."""
    marked = set(base.merged_order(ledger)[1])
    landed = {step for step in harness_report.git_all_lines_merged(root)
              if base.base_step(step) == step}
    return marked | landed


def read_tsv(path, parse, notes):
    with open(path, "r", encoding="utf-8") as f:
        return parse_text(f.read(), parse, notes)


def parse_text(text, parse, notes):
    def skipped(file, lineno, line, got, want):
        notes.append("%s line %d: %d fields, want %d: skipped"
                     % (file, lineno, got, want))
    return parse(text, on_bad_row=skipped)


def build_parser():
    parser = argparse.ArgumentParser(
        description="Cost per role and model, and the price of each pool, "
        "from the ledger and the meters")
    sub = parser.add_subparsers(dest="command", required=True)
    data = sub.add_parser("data", help="cost, tokens and outcomes by role "
                          "and model")
    data.add_argument("--since", help="ISO time or date; jobs from then on")
    data.add_argument("--until", help="ISO time or date; jobs before it")
    price = sub.add_parser(
        "price", help="what one more unit of use costs in each pool now")
    plan_command = sub.add_parser(
        "plan", help="each weekly pool against its target line, its "
        "forecast and price to the reset, and each role's pick")
    reserve = sub.add_parser(
        "reserve", help="what a weekly pool keeps for deciding reviews until "
        "its reset, and what is free to spend; exits 0 (any job may spend), "
        "10 (only deciding reviews) or 11 (nothing)")
    reserve.add_argument("pool", help="a weekly pool, such as 'OpenCode Go "
                         "week' (read from the Go meter, not the state)")
    for command in (price, plan_command, reserve):
        command.add_argument(
            "--days", type=float, default=pool_price.DEFAULT_WINDOW_DAYS,
            help="the days before now that measure the merge rate and the "
            "draw per merged step (default: %(default)g)")
        command.add_argument("--state", help="the dashboard's state.json "
                             "(default: in $DCFS_DASHBOARD_DIR)")
    for command in (data, price, plan_command, reserve):
        command.add_argument("--root", help="repository root (default: as "
                             "harness_report.py)")
        command.add_argument("--json", action="store_true",
                             help="print the JSON, not the table")
    return parser


def env_for(root, environ, err):
    return dataclasses.replace(
        dashboard.Env.from_environ(environ), main_repo=root, stderr=err,
        read_meters=False)


def read_readings(env, notes):
    """dashboard.week_readings, with what it could not read in `notes`."""
    return dashboard.week_readings(env, {"errors": []}, notes)


def read_inputs(env, root, findings=True):
    """(ledger, findings, runs, readings, notes) of the repository at `root`.

    `findings` is False where only the cost is wanted: the review findings
    only fill the reviewers' outcomes, so a plan does not need their file.
    """
    notes = []
    # The ledger is local state in the dashboard directory, not a plan file.
    try:
        ledger = read_tsv(env.ledger_path(), base.parse_ledger, notes)
    except OSError as e:
        raise base.ledger_error(e, env.ledger_path()) from None
    found = []
    if findings:
        try:
            text = review_findings.ledger_text(root)
        except FileNotFoundError:
            notes.append("review findings: no %s directory, so no outcomes"
                         % review_findings.REVIEWS_DIR)
        else:
            found = parse_text(text, base.parse_findings, notes)
    runs = cost_data.load_runs(env.foreman_runs, notes)
    return ledger, found, runs, read_readings(env, notes), notes


def collect(root, environ, err, since, until):
    """(env, the cost data) of the repository at `root`."""
    env = env_for(root, environ, err)
    ledger, findings, runs, readings, notes = read_inputs(env, root)
    return env, cost_data.build(
        ledger, findings, runs, readings, merged_steps(root, ledger), since,
        until, notes)


def readme_of(root):
    """(path, text) of the plan's README; text is None if it cannot be read."""
    path = os.path.join(root, "docs", "plan", "README.md")
    try:
        with open(path, "r", encoding="utf-8") as f:
            return path, f.read()
    except OSError:
        return path, None


def demand_of(env, root, now, days):
    """(cost_data.demand over the repository at `root`, the readings it was
    made from)."""
    ledger, _, runs, readings, notes = read_inputs(env, root, findings=False)
    return cost_data.demand(ledger, runs, readings,
                            merged_steps(root, ledger), now, days,
                            readme_of(root), notes), readings


def state_pools(path):
    """The pool rows of the dashboard's state file."""
    try:
        with open(path, "r", encoding="utf-8") as f:
            return json.load(f)["pools"]
    except FileNotFoundError as e:
        raise UsageError("no state at %s; run `python3 -I "
                         "tools/agents/dashboard.py refresh` first"
                         % path) from e


def run_price(args, env, root, now, environ, err):
    """The result of `price`: prices of the state's pools at `now`."""
    pools = state_pools(args.state or env.path("state.json"))
    (queue, rate, drawn, notes, _), _ = demand_of(
        env_for(root, environ, err), root, now, args.days)
    return pool_price.price(pools, now, queue, rate, drawn, notes)


def demand_and_jobs(env, root, now, days):
    """(ledger, readings, demanded, jobs): cost_data.demand (`demanded`)
    and cost_data.recent_jobs over the inputs of the repository at `root`,
    read once."""
    ledger, _, runs, readings, notes = read_inputs(env, root, findings=False)
    demanded = cost_data.demand(
        ledger, runs, readings, merged_steps(root, ledger), now, days,
        readme_of(root), notes)
    jobs = cost_data.recent_jobs(ledger, runs, readings, now, days, notes)
    return ledger, readings, demanded, jobs


def run_plan(args, env, root, now, environ, err):
    """The result of `plan`: the state's weekly pools, their reserve and
    forecast, and each role's pick."""
    pools = state_pools(args.state or env.path("state.json"))
    plan_env = env_for(root, environ, err)
    try:
        chains, avail = cost_data.load_chains(plan_env.chains,
                                              plan_env.availability)
    except model_chain.ChainError as e:
        raise UsageError(str(e)) from e
    ledger, readings, demanded, jobs = demand_and_jobs(
        plan_env, root, now, args.days)
    queue, rate, drawn, notes, role_costs = demanded
    return cost_data.plan(pools, now, readings, queue, rate, drawn, chains,
                          avail, notes, role_costs, jobs=jobs,
                          busy=cost_data.free_pool_busy(ledger, now))


def go_week_row(read_meter):
    """(the Go week as a pool row, its five-hour window) from the meter.

    The meter varies, so it is read now and not taken from the dashboard's
    last refresh (docs/style.md, "No statistical methods on things which can
    be known definitively").
    """
    try:
        status = read_meter()
    except opencode_go.GoMeterError as e:
        raise UsageError("cannot read the Go meter: %s" % e) from e
    week = status.windows["week"]
    five = status.windows["fiveHour"]
    row = {"name": quota_share.GO_WEEK, "kind": "weekly",
           "used_pct": week.percent, "resets": base.fmt(week.resets)}
    return row, {"pct": five.percent,
                 "resets": five.resets and base.fmt(five.resets)}


def run_reserve(args, env, root, now, environ, err, read_meter):
    """The result of `reserve`: the pool's reserve and gate at `now`."""
    if args.pool not in quota_share.POOLS:
        raise UsageError("%r is not one of the weekly pools: %s" % (
            args.pool, ", ".join(quota_share.POOLS)))
    five = None
    if args.pool == quota_share.GO_WEEK:
        pool, five = go_week_row(read_meter)
    else:
        pools = state_pools(args.state or env.path("state.json"))
        pool = next((p for p in pools if p["name"] == args.pool), None)
        if pool is None:
            raise UsageError("the state has no pool %r" % args.pool)
    _, _, (queue, rate, _, notes, _), jobs = demand_and_jobs(
        env_for(root, environ, err), root, now, args.days)
    entry = cost_reserve.reserve(
        pool, now, queue, rate, cost_reserve.review_points(jobs, args.pool),
        cost_reserve.job_points(jobs, args.pool), five)
    entry["notes"] = list(dict.fromkeys(entry["notes"] + notes))
    return entry


class UsageError(Exception):
    """A usage or input problem, ready to print."""


def main(argv, stdout=None, stderr=None, environ=None, clock=None,
         go_meter=None):
    """Runs the tool; returns the exit code.

    `go_meter` returns an opencode_go.GoStatus or raises GoMeterError; by
    default it reads the console, with the credential under $HOME.
    """
    out = stdout or sys.stdout
    err = stderr or sys.stderr
    environ = os.environ if environ is None else environ
    clock = clock or (lambda: datetime.datetime.now(datetime.timezone.utc))
    try:
        args = build_parser().parse_args(argv)
    except SystemExit as e:
        return e.code
    root = harness_report.find_repo_root(args.root, environ)
    code = 0
    try:
        if args.command == "reserve":
            if args.days <= 0:
                raise UsageError("--days: must be positive")
            read_meter = go_meter or (lambda: opencode_go.read_status(
                opencode_go.db_path(environ.get("HOME", "/"))))
            result = run_reserve(args, dashboard.Env.from_environ(environ),
                                 root, clock(), environ, err, read_meter)
            text = cost_reserve.render_text(result)
            code = cost_reserve.exit_status(result)
        elif args.command in ("price", "plan"):
            if args.days <= 0:
                raise UsageError("--days: must be positive")
            env = dashboard.Env.from_environ(environ)
            if args.command == "price":
                result = run_price(args, env, root, clock(), environ, err)
                text = pool_price.render_text(result)
            else:
                result = run_plan(args, env, root, clock(), environ, err)
                text = "\n".join(dashboard.plan_lines(result)
                                 + dashboard.pick_lines(result)) + "\n"
        else:
            for flag in ("since", "until"):
                if getattr(args, flag) is not None:
                    try:
                        base.parse_time(getattr(args, flag))
                    except ValueError as e:
                        raise UsageError("--%s: not a time: %r" % (
                            flag, getattr(args, flag))) from e
            _, result = collect(root, environ, err, args.since, args.until)
            text = cost_data.render_text(result)
    except (UsageError, OSError, ValueError) as e:
        err.write("cost_model: %s\n" % e)
        return EXIT_USAGE
    out.write(json.dumps(result, indent=2) + "\n" if args.json else text)
    return code


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
