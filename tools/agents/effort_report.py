# SPDX-License-Identifier: MIT
"""The effort report: who drew the pools' meters, and how much of it
admission charged, for a window (F736).

Four sections, from the records admission and the meters keep, for
--since .. --until (the end defaults to now):

1. Decisions: the admission decisions in the window, counted per owner
   and kind with the pools each was judged by, and the most common
   refusal. A torn or corrupt line of the log is dropped and counted,
   and a log that cannot be read is said.
2. Meter rise: per pool, the sum of the increases between consecutive
   readings in the window. A drop is a reset and adds nothing, and a
   reading before the window is not part of its rise.
3. Admission-charged share: per pool that rose, the points admission's
   measured turn and job charges (the cost measurements' samples
   observed in the window) are of the rise.
4. Outside admission, by source: per pool that rose, the rise the
   charged record does not cover, and the sources measured or
   estimated against it: the coordinators' surviving turn logs
   (priced, but not subtracted: they overlap the charged record), the
   worker runs' stamped session logs (subtracted), the dispatch
   ledger's rows (estimated at the fitted rates; they repeat the
   runs, so they are subtracted only where no run survives), Main's
   transcripts (on the Claude plan), and russ's own Max use (never
   measured). What is left is unattributed, for the pool the report
   prices as main.

A pool is a parallel window on the same reads where a strictly longer
window of the pools file draws one of its providers (a session window
under its weekly one); its outside is said, so it is not subtracted
twice. The figures are the records' own: the meter's used_pct, the
samples' points, the logs' cache reads at the pool's fitted rate
(points_per_read). Where a record cannot be read, the section says so
instead of guessing. See README.md in this directory.
"""

import argparse
import collections
import datetime
import json
import os
import sys
import tomllib

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import quota_share  # noqa: E402

# The records the report reads, beside the meters' own (admission's
# DEFAULT_*).
DEFAULT_DECISIONS = "~/.cache/dcfs/admission_decisions.jsonl"
DEFAULT_HISTORY = "~/.cache/dcfs-dashboard/pools_history.json"
DEFAULT_MEASUREMENTS = "~/.cache/dcfs-dashboard/cost_measurements.json"
# The coordinators' session states, foreman-N.session.json, live in the
# cache directory itself (liveness_scan's CACHE_DIR).
DEFAULT_SESSIONS = "~/.cache/dcfs"
DEFAULT_RUNS = "~/.cache/dcfs/foreman-runs"
DEFAULT_LEDGER = "~/.cache/dcfs-dashboard/dispatch_ledger.tsv"
DEFAULT_POOLS = "~/.config/dcfs/pools.toml"

# The rank of a pool's window kind, shortest first: a pool is a parallel
# window where a strictly longer kind draws one of its providers.
KIND_RANK = {"credit": 0, "daily": 1, "session": 2, "weekly": 3,
             "monthly": 4}


class _ParseError(Exception):
    """An argument error: the usage and the error went to err."""


class _Parser(argparse.ArgumentParser):
    """The parser that writes its usage and error to the report's err
    stream and raises, so main returns 2 where argparse would exit."""

    def __init__(self, *args, err, **kwargs):
        super().__init__(*args, **kwargs)
        self._err = err

    def error(self, message):
        self.print_usage(self._err)
        self._err.write("%s: error: %s\n" % (self.prog, message))
        raise _ParseError(message)


def expand(path):
    """`path` with a leading ~ made the HOME of the environment; None for
    a ~ path when HOME is not set (admission.expand)."""
    if path.startswith("~"):
        home = os.environ.get("HOME")
        return None if not home else home + path[1:]
    return path


def home(path):
    """`path` with a leading ~ made the HOME of the environment; `path`
    itself where HOME is not set (the reader then says it cannot be
    read)."""
    if path is None:
        return None
    expanded = expand(path)
    return path if expanded is None else expanded


def parse_time(text):
    """The instant of an ISO time, Z or offset-bearing; a time that names
    no timezone is UTC. Raises ValueError where it is not a time."""
    at = datetime.datetime.fromisoformat(text.replace("Z", "+00:00"))
    return at if at.tzinfo else at.replace(tzinfo=datetime.timezone.utc)


def fmt(value):
    """A measured figure's text, rounded off the last binary digit (30.0,
    not 30.000000000000004)."""
    return str(round(value, 6))


def read_pools(path):
    """The pools file's [[pool]] tables: each's name, kind and providers."""
    with open(path, "rb") as f:
        doc = tomllib.load(f)
    pools = []
    for table in doc.get("pool") or []:
        if not isinstance(table, dict):
            continue
        pools.append({"name": str(table.get("name") or ""),
                      "kind": str(table.get("kind") or ""),
                      "providers": [str(provider)
                                    for provider
                                    in table.get("providers") or []]})
    return pools


def pools_file(named):
    """(pools, note, problem) for the parallel windows: the named file
    where one is named, else the default. A named file that cannot be
    read is a problem (no report without it); a default that cannot be
    read is a note (the windows are simply not marked)."""
    if named is not None:
        path = expand(named)
        if path is None:
            return None, None, ("no report without a pools file: HOME is "
                                "not set for %s" % named)
        try:
            return read_pools(path), None, None
        except (OSError, tomllib.TOMLDecodeError) as error:
            return None, None, ("no report without a pools file: %s: %s"
                                % (path, error))
    path = expand(DEFAULT_POOLS)
    if path is None:
        return None, ("  (no pools file: HOME is not set; parallel "
                      "windows are not marked)"), None
    try:
        return read_pools(path), None, None
    except (OSError, tomllib.TOMLDecodeError):
        return None, ("  (no pools file at the default path; parallel "
                      "windows are not marked)"), None


def parallel_names(pools):
    """The names of the pools that are a parallel window on the same
    reads: a pool whose providers a pool of a strictly longer window
    kind also draws (a session window under its weekly one)."""
    names = set()
    for pool in pools:
        if pool["kind"] not in KIND_RANK or not pool["providers"]:
            continue
        for other in pools:
            if other is pool or other["kind"] not in KIND_RANK:
                continue
            if (KIND_RANK[other["kind"]] > KIND_RANK[pool["kind"]]
                    and set(pool["providers"]) & set(other["providers"])):
                names.add(pool["name"])
    return names


def load_readings(path, since, until):
    """{pool: [(when, used_pct)]} of the meter history's readings in the
    window, oldest first; {} where the history cannot be read or has
    none in the window."""
    try:
        with open(path, "r", encoding="utf-8") as f:
            rows = json.load(f)
    except (OSError, ValueError):
        return {}
    readings = {}
    for row in rows if isinstance(rows, list) else []:
        if not isinstance(row, dict):
            continue
        try:
            pool = row["pool"]
            when = parse_time(row["when"])
            used = float(row["used_pct"])
        except (KeyError, TypeError, ValueError):
            continue
        if since <= when <= until:
            readings.setdefault(pool, []).append((when, used))
    for pool in readings:
        readings[pool].sort()
    return readings


def rise_of(readings):
    """The meter's rise over its readings: the sum of the increases
    between consecutive readings. A drop is a reset and adds nothing,
    and the rise of a new window before its first reading is not seen
    and adds nothing."""
    return sum(b - a for (_when, a), (_next, b)
               in zip(readings, readings[1:]) if b > a)


def load_measurements(path, since, until):
    """({pool: points} of the samples observed in the window, {pool:
    points_per_read} of the fitted rates); ({}, {}) where the file
    cannot be read."""
    try:
        with open(path, "r", encoding="utf-8") as f:
            doc = json.load(f)
    except (OSError, ValueError):
        return {}, {}
    if not isinstance(doc, dict):
        return {}, {}
    charged = collections.defaultdict(float)
    for sample in doc.get("samples") or []:
        if not isinstance(sample, dict):
            continue
        try:
            when = parse_time(sample["observed_at"])
            points = float(sample["points"])
        except (KeyError, TypeError, ValueError):
            continue
        if since <= when <= until:
            charged[sample["pool"]] += points
    rates = {}
    for pool, rate in (doc.get("rates") or {}).items():
        if not isinstance(rate, dict):
            continue
        try:
            rates[pool] = float(rate["points_per_read"])
        except (KeyError, TypeError, ValueError):
            continue
    return charged, rates


def event_reads(event):
    """(when, reads) of a stamped log line, or (None, 0): the opencode
    step_finish (a millisecond stamp, part.tokens.cache.read) and the
    claude assistant (an ISO stamp, message.usage.cache_read_input_tokens).
    """
    if not isinstance(event, dict):
        return None, 0
    if event.get("type") == "step_finish":
        try:
            when = datetime.datetime.fromtimestamp(
                event["timestamp"] / 1000, tz=datetime.timezone.utc)
        except (KeyError, TypeError, ValueError, OverflowError, OSError):
            return None, 0
        reads = (((event.get("part") or {}).get("tokens") or {})
                 .get("cache") or {}).get("read")
    elif event.get("type") == "assistant":
        try:
            when = parse_time(event["timestamp"])
        except (KeyError, TypeError, ValueError):
            return None, 0
        reads = ((event.get("message") or {}).get("usage") or {}) \
            .get("cache_read_input_tokens")
    else:
        return None, 0
    try:
        return when, int(reads or 0)
    except (TypeError, ValueError):
        return None, 0


def stamped_reads(path, since, until):
    """The reads a stamped log records in the window, or None where the
    log cannot be read; a line that is not a stamped event is skipped."""
    try:
        with open(path, "r", encoding="utf-8") as f:
            text = f.read()
    except OSError:
        return None
    reads = 0
    for line in text.splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            event = json.loads(line)
        except ValueError:
            continue
        when, count = event_reads(event)
        if when is not None and since <= when <= until:
            reads += count
    return reads


def pool_of_row(model, agent):
    """The pool a model ran on through an agent: quota_share.pool_of on
    the model and the agent as the row's agent (a missing one is none)."""
    return quota_share.pool_of({"model": str(model or ""),
                                "agent": str(agent or ""),
                                "notes": ""})


def coordinator_sessions(directory, since, until, rates):
    """(status, [(label, points, pool)]) of the coordinators whose turn
    logs survive and whose model a pool prices. The state is the
    session's .session.json (its model and backend); the log is its
    .turns.jsonl beside it. Status "measured", "no-log" (no turn log
    survives) or "unpriced" (logs survive, none priced)."""
    items = []
    logged = False
    try:
        names = sorted(os.listdir(directory))
    except OSError:
        names = []
    for name in names:
        if not name.endswith(".session.json"):
            continue
        state_path = os.path.join(directory, name)
        try:
            with open(state_path, "r", encoding="utf-8") as f:
                state = json.load(f)
        except (OSError, ValueError):
            continue
        if not isinstance(state, dict):
            continue
        reads = stamped_reads(state_path + ".turns.jsonl", since, until)
        if reads is None:
            continue
        logged = True
        pool = pool_of_row(state.get("model"), state.get("backend"))
        rate = rates.get(pool) if pool is not None else None
        if rate is None:
            continue
        items.append((name[:-len(".session.json")], reads * rate, pool))
    if items:
        return "measured", items
    return ("no-log" if not logged else "unpriced"), []


def foreman_runs(directory, since, until, rates):
    """(status, [(run/session, points, pool)], completed) of the worker
    runs: a run is completed where its tokens.json names its sessions.
    A session's reads are its stamped log's in the window, or its
    tokens.json's usage where no log survives and the run ended in the
    window (tokens.json's mtime). Status "measured", "no-run" or
    "unpriced"."""
    items = []
    completed = False
    try:
        names = sorted(os.listdir(directory))
    except OSError:
        names = []
    for name in names:
        tokens_path = os.path.join(directory, name, "tokens.json")
        try:
            with open(tokens_path, "r", encoding="utf-8") as f:
                tokens = json.load(f)
        except (OSError, ValueError):
            continue
        if not isinstance(tokens, dict) or not isinstance(
                tokens.get("sessions"), list):
            continue
        completed = True
        try:
            ended = datetime.datetime.fromtimestamp(
                os.path.getmtime(tokens_path), tz=datetime.timezone.utc)
        except OSError:
            ended = None
        for session in tokens["sessions"]:
            if not isinstance(session, dict):
                continue
            label = str(session.get("name") or "?")
            reads = stamped_reads(os.path.join(directory, name,
                                               label + ".jsonl"),
                                  since, until)
            if reads is None and ended is not None \
                    and since <= ended <= until:
                usage = session.get("usage")
                reads = (usage.get("cache_read_tokens")
                         if isinstance(usage, dict) else None)
            if reads is None:
                continue
            pool = pool_of_row(session.get("model"),
                               session.get("backend"))
            rate = rates.get(pool) if pool is not None else None
            if rate is None:
                continue
            items.append(("%s/%s" % (name, label), reads * rate, pool))
    if items:
        return "measured", items, completed
    return ("no-run" if not completed else "unpriced"), [], completed


def ledger_rows(path, since, until):
    """[(agent, model, notes, reads)] of the dispatch ledger's rows in
    the window, by the header's column names; None where the ledger
    cannot be read or its header names none of the columns, [] where it
    has no such rows. A row without a parseable dispatched time is
    skipped, and a bad read count is none."""
    try:
        with open(path, "r", encoding="utf-8") as f:
            lines = f.read().splitlines()
    except OSError:
        return None
    if not lines:
        return []
    header = lines[0].split("\t")
    try:
        dispatched_i = header.index("dispatched")
        agent_i = header.index("agent")
        model_i = header.index("model")
        notes_i = header.index("notes")
        reads_i = header.index("cache_read_tokens")
    except ValueError:
        return None
    rows = []
    for line in lines[1:]:
        cells = line.split("\t")
        if len(cells) <= max(dispatched_i, agent_i, model_i, notes_i,
                             reads_i):
            continue
        try:
            when = parse_time(cells[dispatched_i])
        except (TypeError, ValueError):
            continue
        if not since <= when <= until:
            continue
        try:
            reads = int(cells[reads_i])
        except ValueError:
            reads = 0
        rows.append((cells[agent_i], cells[model_i], cells[notes_i],
                     reads))
    return rows


def main_points(directory, since, until, rates):
    """The points Main's transcripts record in the window: every .jsonl
    under `directory`, stamped as the claude CLI stamps them, at the
    Claude week's fitted rate (Main runs on the Claude plan). None where
    the transcripts cannot be read, or no rate fits them."""
    rate = rates.get(quota_share.CLAUDE_WEEK)
    if rate is None or directory is None:
        return None
    reads = 0
    found = False
    for dirpath, _dirnames, filenames in os.walk(directory):
        for filename in sorted(filenames):
            if not filename.endswith(".jsonl"):
                continue
            found = True
            stamped = stamped_reads(os.path.join(dirpath, filename),
                                    since, until)
            if stamped is not None:
                reads += stamped
    return None if not found else reads * rate


def main_pool_of(rising, parallel, charged, rises):
    """The pool the report prices as main: the non-parallel pool that
    rose with the most charged points, or the most rise where none is
    charged; None where every pool that rose is a parallel window."""
    candidates = [pool for pool in rising if pool not in parallel]
    if not candidates:
        return None
    if any(charged.get(pool, 0.0) > 0 for pool in candidates):
        return max(candidates, key=lambda pool: charged.get(pool, 0.0))
    return max(candidates, key=lambda pool: rises[pool])


def dropped_note(dropped):
    if dropped == 1:
        return "; one line dropped (a torn or corrupt line is dropped)"
    if dropped:
        return "; %d lines dropped (a torn or corrupt line is dropped)" \
            % dropped
    return ""


def decisions_section(path, since, until):
    """The decisions of the window, per owner and kind, with the pools
    each was judged by and the most common refusal; a torn or corrupt
    line is dropped and counted, and a log that cannot be read is
    said."""
    lines = ["1. Decisions"]
    try:
        with open(path, "r", encoding="utf-8") as f:
            text = f.read()
    except OSError as error:
        lines.append("no decisions: %s: %s" % (path, error))
        return lines
    rows, dropped = [], 0
    for line in text.splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            row = json.loads(line)
            when = parse_time(row["at"])
        except (ValueError, TypeError, KeyError):
            dropped += 1
            continue
        if since <= when <= until:
            rows.append(row)
    if not rows:
        lines.append("no decisions in the window" + dropped_note(dropped))
        return lines
    groups = {}
    refusals = collections.Counter()
    for row in rows:
        key = (str(row.get("owner") or "unknown"),
               str(row.get("kind") or "job"))
        group = groups.setdefault(
            key, {"admitted": 0, "refused": 0, "pools": []})
        if row.get("admitted"):
            group["admitted"] += 1
        else:
            group["refused"] += 1
            if row.get("reason"):
                refusals[str(row["reason"])] += 1
        for pool in row.get("pools") or []:
            if isinstance(pool, dict) and pool.get("name") \
                    and pool["name"] not in group["pools"]:
                group["pools"].append(str(pool["name"]))
    lines.append("%d decision%s in the window%s"
                 % (len(rows), "" if len(rows) == 1 else "s",
                    dropped_note(dropped)))
    header = ["owner", "kind", "admitted", "refused", "pools"]
    body = [[owner, kind, str(group["admitted"]), str(group["refused"]),
             ", ".join(group["pools"])]
            for (owner, kind), group in sorted(groups.items())]
    widths = [max(len(header[i]),
                  max((len(row[i]) for row in body), default=0))
              for i in range(len(header))]
    lines.append("  ".join(cell.ljust(widths[i])
                           for i, cell in enumerate(header)).rstrip())
    for row in body:
        lines.append("  ".join(cell.ljust(widths[i])
                               for i, cell in enumerate(row)).rstrip())
    if refusals:
        lines.append("most common refusal: %s"
                     % refusals.most_common(1)[0][0])
    return lines


def rise_section(rises):
    lines = ["2. Meter rise"]
    if not rises:
        lines.append("no readings in the window")
        return lines
    for pool in sorted(rises):
        lines.append("%s: %s" % (pool, fmt(rises[pool])))
    return lines


def charged_section(rises, charged):
    lines = ["3. Admission-charged share",
             "admission's measured turn/job charges, per pool"]
    rising = [pool for pool in rises if rises[pool] > 0]
    if not rising:
        lines.append("no rise in the window")
        return lines
    for pool in sorted(rising):
        rise = rises[pool]
        points = charged.get(pool, 0.0)
        line = ("%s: charged %s of a %s rise (%s%% of the rise)"
                % (pool, fmt(points), fmt(rise),
                   fmt(100.0 * points / rise)))
        if points == 0:
            line += "; whole rise is outside admission's record"
        lines.append(line)
    return lines


def outside_section(rises, charged, parallel, pools_note, since, until,
                    sessions_dir, runs_dir, main_dir, ledger_path, rates):
    lines = ["4. Outside admission, by source"]
    if pools_note:
        lines.append(pools_note)
    rising = sorted(pool for pool in rises if rises[pool] > 0)
    if not rising:
        lines.append("no rise in the window")
        return lines
    for pool in rising:
        line = "%s: outside %s" % (pool,
                                   fmt(rises[pool] - charged.get(pool, 0.0)))
        if pool in parallel:
            line += "; parallel window on the same reads"
        lines.append(line)

    status, sessions = coordinator_sessions(sessions_dir, since, until,
                                            rates)
    if status == "measured":
        lines.append("  coordinator sessions: measured %s points (not "
                     "subtracted; they overlap the charged record)"
                     % fmt(sum(points for _label, points, _pool in sessions)))
        for label, points, _pool in sessions:
            lines.append("    %s %s" % (label, fmt(points)))
    elif status == "no-log":
        lines.append("  coordinator sessions: cannot be measured: no turn "
                     "log survives")
    else:
        lines.append("  coordinator sessions: cannot be measured: no pool "
                     "prices their models")

    status, runs, completed = foreman_runs(runs_dir, since, until, rates)
    if status == "measured":
        lines.append("  foreman jobs (worker runs): measured %s points"
                     % fmt(sum(points for _label, points, _pool in runs)))
        for label, points, _pool in runs:
            lines.append("    %s %s" % (label, fmt(points)))
    elif status == "no-run":
        lines.append("  foreman jobs (worker runs): cannot be measured: "
                     "no completed run")
    else:
        lines.append("  foreman jobs (worker runs): cannot be measured: no "
                     "stamped reads survive in the window")

    rows = ledger_rows(ledger_path, since, until)
    priced = collections.defaultdict(float)
    unpriced = collections.Counter()
    if rows:
        for agent, model, notes, reads in rows:
            pool = quota_share.pool_of({"model": model, "agent": agent,
                                        "notes": notes})
            rate = rates.get(pool) if pool is not None else None
            if rate is None:
                if pool is not None:
                    unpriced[pool] += reads
            else:
                priced[pool] += reads * rate
    if rows is None or not rows:
        lines.append("  dispatch ledger: no ledger rows")
    else:
        if priced:
            note = (" (repeats the runs, not subtracted)" if completed
                    else "")
            lines.append("  dispatch ledger: estimated %s points%s"
                         % (fmt(sum(priced.values())), note))
        for pool in sorted(unpriced):
            lines.append("  dispatch ledger: no fitted rate prices: %d "
                         "cache reads (%s)" % (unpriced[pool], pool))

    points = main_points(main_dir, since, until, rates)
    if main_dir is None:
        lines.append("  Main: cannot be measured: no transcripts named")
    elif points is None:
        lines.append("  Main: cannot be measured: its transcripts cannot "
                     "be read")
    else:
        lines.append("  Main: measured %s points" % fmt(points))
    lines.append("  russ's own Max use: cannot be measured")

    pool = main_pool_of(rising, parallel, charged, rises)
    if pool is None:
        lines.append("  unattributed: not measured: no non-parallel pool "
                     "with a rise")
        return lines
    subtracted = sum(points for _label, points, run_pool in runs
                     if run_pool == pool)
    if points is not None and pool == quota_share.CLAUDE_WEEK:
        subtracted += points
    if not completed:
        subtracted += priced.get(pool, 0.0)
    outside = rises[pool] - charged.get(pool, 0.0)
    lines.append("  unattributed: %s" % fmt(max(0.0, outside - subtracted)))
    return lines


def main(argv, out, err):
    """The report to `out`, 0 on success, 1 on a bad time or a named
    pools file that cannot be read, 2 on a bad argument."""
    parser = _Parser("effort_report", err=err,
                     description="The effort report: who drew the pools' "
                                 "meters, and how much of it admission "
                                 "charged, for a window.")
    parser.add_argument("--since", required=True,
                        help="the window's start, an ISO time")
    parser.add_argument("--until", help="the window's end (default: now)")
    parser.add_argument("--decisions-log", default=DEFAULT_DECISIONS)
    parser.add_argument("--pools-history", default=DEFAULT_HISTORY)
    parser.add_argument("--cost-measurements",
                        default=DEFAULT_MEASUREMENTS)
    parser.add_argument("--sessions", default=DEFAULT_SESSIONS)
    parser.add_argument("--runs", default=DEFAULT_RUNS)
    parser.add_argument("--main-transcripts",
                        help="the directory of Main's transcripts "
                             "(none by default)")
    parser.add_argument("--dispatch-ledger", default=DEFAULT_LEDGER)
    parser.add_argument("--pools",
                        help="the pools file (default: %s)" % DEFAULT_POOLS)
    try:
        args = parser.parse_args(list(argv))
    except _ParseError:
        return 2

    times = {}
    for flag, text in (("--since", args.since), ("--until", args.until)):
        if text is None:
            continue
        try:
            times[flag] = parse_time(text)
        except (TypeError, ValueError):
            err.write("effort report: %s is not a time: %s\n"
                      % (flag, text))
            return 1
    since = times["--since"]
    until = times.get("--until") or datetime.datetime.now(
        datetime.timezone.utc)

    # The default paths name ~; make them the HOME of the environment.
    args.decisions_log = home(args.decisions_log)
    args.pools_history = home(args.pools_history)
    args.cost_measurements = home(args.cost_measurements)
    args.sessions = home(args.sessions)
    args.runs = home(args.runs)
    args.main_transcripts = home(args.main_transcripts)
    args.dispatch_ledger = home(args.dispatch_ledger)

    pools, pools_note, problem = pools_file(args.pools)
    if problem is not None:
        err.write("effort report: %s\n" % problem)
        return 1

    readings = load_readings(args.pools_history, since, until)
    rises = {pool: rise_of(rs) for pool, rs in readings.items()}
    charged, rates = load_measurements(args.cost_measurements,
                                       since, until)
    parallel = parallel_names(pools or [])

    lines = ["effort report %s .. %s" % (since.isoformat(),
                                         until.isoformat()),
             ""]
    lines += decisions_section(args.decisions_log, since, until)
    lines += [""]
    lines += rise_section(rises)
    lines += [""]
    lines += charged_section(rises, charged)
    lines += [""]
    lines += outside_section(rises, charged, parallel, pools_note, since,
                             until, args.sessions, args.runs,
                             args.main_transcripts, args.dispatch_ledger,
                             rates)
    out.write("\n".join(lines) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:], sys.stdout, sys.stderr))
