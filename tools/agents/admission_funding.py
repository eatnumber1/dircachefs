# SPDX-License-Identifier: MIT
"""Measured dependency funding episodes (F941/Main 391).

Attribution is structured execution metadata, never a guess from message
text, a run's mtime, or nearby aggregate quota growth. A homogeneous episode
can be priced per completed worker unit and per co-drawn pool point. Mixed
profiles cannot apportion their shared coordination cost without evidence.
"""

import datetime
import json
import os
import re

import admission_reservations as reservations


def _events(path):
    with open(path, encoding="utf-8", errors="replace") as stream:
        for line in stream:
            try:
                value = json.loads(line)
            except ValueError:
                continue
            if isinstance(value, dict):
                yield value


def _seconds(event):
    stamp = event.get("timestamp")
    return stamp / 1000 if reservations.points(stamp) else None


def _reads(event):
    if event.get("type") == "step_finish":
        try:
            value = event["part"]["tokens"]["cache"]["read"]
        except (KeyError, TypeError):
            return None
    elif event.get("type") == "result":
        try:
            value = event["usage"]["cache_read_input_tokens"]
        except (KeyError, TypeError):
            return None
    else:
        return 0
    return value if reservations.points(value) else None


def _iso(seconds):
    return datetime.datetime.fromtimestamp(seconds,
        datetime.timezone.utc).isoformat()


def main_transcripts(projects, checkout):
    """Main's Claude Code transcript directory: the projects directory's
    entry for the main checkout, named as Claude Code names it (each
    character that is not a letter or digit becomes "-", as the entries
    under ~/.claude/projects show)."""
    return os.path.join(projects, re.sub(r"[^A-Za-z0-9]", "-",
                                         os.path.abspath(checkout)))


def _message_reads(usage):
    """Cached-read tokens of one assistant message's usage; the
    per-iteration counts when present (the top-level count is then 0)."""
    if not isinstance(usage, dict):
        return None
    rows = usage.get("iterations")
    if isinstance(rows, list) and rows:
        values = [row.get("cache_read_input_tokens") if isinstance(row, dict)
                  else None for row in rows]
        if all(reservations.points(value) for value in values):
            return sum(values)
        return None
    value = usage.get("cache_read_input_tokens")
    return value if reservations.points(value) else None


def read_main(directory, since, now):
    """Main's cached reads between `since` and `now` from its own session
    transcripts (Main 400): one row per assistant message (a message is
    written once per content block, with one usage), side chains left out.
    {"reads", "messages", "source"}; an unreadable directory is unknown."""
    try:
        names = sorted(os.listdir(directory))
    except OSError as error:
        return {"reads": None, "messages": 0, "source": directory,
                "reason": "unreadable Main transcripts %s: %s"
                          % (directory, error)}
    found = {}
    for name in names:
        path = os.path.join(directory, name)
        if not name.endswith(".jsonl") or not os.path.isfile(path):
            continue
        if os.path.getmtime(path) < since.timestamp():
            continue
        for event in _events(path):
            if event.get("type") != "assistant" or event.get("isSidechain"):
                continue
            message = event.get("message")
            stamp = event.get("timestamp")
            if not isinstance(message, dict) or not isinstance(stamp, str):
                continue
            try:
                when = datetime.datetime.fromisoformat(
                    stamp.replace("Z", "+00:00"))
            except ValueError:
                continue
            reads = _message_reads(message.get("usage"))
            if not since <= when <= now or reads is None:
                continue
            ident = message.get("id") or event.get("uuid")
            found[ident] = max(found.get(ident, 0), reads)
    return {"reads": sum(found.values()), "messages": len(found),
            "source": directory}


def read_episodes(sessions, pools_of_model, since, now):
    """Completed stamped turns with exact originating identities.

    Bootstrap and resumed turn spans sharing one batch reservation form one
    funding episode. Any unclosed/invalid span invalidates the whole episode.
    Legacy unstamped steps do not become funding observations via gap guesses.
    """
    found = {}
    invalid = set()
    issues = []
    for name in sorted(os.listdir(sessions)):
        if not name.endswith(".session.json"):
            continue
        state = os.path.join(sessions, name)
        source = state + ".turns.jsonl"
        try:
            with open(state, encoding="utf-8") as stream:
                session = json.load(stream)
            if not isinstance(session, dict) or not isinstance(
                    session.get("model"), str):
                continue
            active = None
            for event in _events(source):
                seconds = _seconds(event)
                if event.get("type") == "dcfs_turn":
                    key = tuple(event.get(field) for field in (
                        "reservation", "coordinator_state", "coordinator"))
                    identity = all(isinstance(value, str) and value
                                   for value in key)
                    model = event.get("model")
                    backend = event.get("backend")
                    valid = (identity
                             and key[1] == state and seconds is not None
                             and since.timestamp() <= seconds
                             <= now.timestamp()
                             and isinstance(model, str) and bool(model)
                             and backend in ("opencode", "claude"))
                    if event.get("event") == "start":
                        if active is not None:
                            invalid.add(active["key"])
                        origins = event.get("origins")
                        active = ({"key": key, "start": seconds,
                                   "last": seconds, "reads": 0, "events": [],
                                   "origins": [origin for origin in (
                                       origins if isinstance(origins, list)
                                       else []) if isinstance(origin, dict)],
                                   "model": model, "backend": backend,
                                   "pools": sorted({pool["name"] for pool in
                                       pools_of_model("claude" if backend ==
                                                      "claude" else model)})}
                                  if valid else None)
                        if not valid:
                            if identity and key[1] == state:
                                invalid.add(key)
                            issues.append({"source": source,
                                "reason": "turn has no valid funding identity"})
                    elif event.get("event") == "end":
                        if active is not None:
                            if (not valid or key != active["key"]
                                    or seconds <= active["start"]
                                    or seconds < active["last"]
                                    or model != active["model"]
                                    or backend != active["backend"]
                                    or active["reads"] is None):
                                invalid.add(active["key"])
                            else:
                                row = found.setdefault(key, {
                                    "id": key[0], "state": key[1],
                                    "owner": key[2], "pools": active["pools"],
                                    "coordinator_model": model,
                                    "reads": 0, "service_seconds": 0,
                                    "events": [], "origins": [],
                                    "started_at": _iso(active["start"]),
                                    "ended_at": _iso(seconds),
                                    "source": source})
                                if (row["pools"] != active["pools"]
                                        or row["coordinator_model"] != model):
                                    invalid.add(key)
                                row["reads"] += active["reads"]
                                row["origins"].extend(active["origins"])
                                row["events"].extend(
                                    (seconds if stamp is None else stamp,
                                     kind, count)
                                    for stamp, kind, count in active["events"])
                                row["service_seconds"] += (
                                    seconds - active["start"])
                                row["ended_at"] = _iso(seconds)
                        active = None
                elif active is not None:
                    read = _reads(event)
                    if event.get("type") == "step_finish" and (
                            seconds is None or not active["start"] <= seconds
                            <= now.timestamp()):
                        read = None
                    elif seconds is not None:
                        active["last"] = max(active["last"], seconds)
                    if read is None:
                        active["reads"] = None
                    elif active["reads"] is not None:
                        active["reads"] += read
                        if event.get("type") in ("step_finish", "result"):
                            active["events"].append((
                                seconds if event["type"] == "step_finish"
                                else None, "finish", read))
            if active is not None:
                invalid.add(active["key"])
        except (OSError, ValueError, TypeError):
            issues.append({"source": source,
                           "reason": "unreadable turn evidence"})
    for key in invalid:
        found.pop(key, None)
        issues.append({"episode": key[0], "owner": key[2],
                       "reason": "incomplete or invalid stamped episode"})
    return list(found.values()), issues


def rate_logs(episodes):
    """Only identity/model-stamped completed turns calibrate funding costs."""
    result = {}
    for episode in episodes:
        source = episode["source"] + "#" + episode["id"]
        for pool in episode["pools"]:
            result.setdefault(pool, {})[source] = episode["events"]
    return result


def read_jobs(runs, since):
    """[{"job", "parent", "owner"}]: each run whose tokens.json names the
    coordinator turn that launched it, whatever the worker's backend. The
    mtime only prunes old completed runs; it is no observation time."""
    found = []
    try:
        names = sorted(os.listdir(runs))
    except OSError:
        return found
    for name in names:
        path = os.path.join(runs, name, "tokens.json")
        try:
            if os.path.getmtime(path) < since.timestamp():
                continue
            with open(path, encoding="utf-8") as stream:
                body = json.load(stream)
        except (OSError, ValueError):
            continue
        parent = (body.get("coordinator_turn") if isinstance(body, dict)
                  else None)
        if isinstance(parent, str) and parent:
            found.append({"job": name, "parent": parent,
                          "owner": body.get("coordinator")})
    return found


def read_workers(runs, pools_of_model, since, now):
    """Recorded worker cache reads, not a reservation's upper cost envelope.

    OpenCode's session-named JSONL carries timestamps; tokens.json carries
    final counts, duration and the originating turn. Both must agree. Other
    backends without worker timing remain uncertain, not mtime-timestamped.
    """
    workers, logs, issues = [], {}, []
    try:
        names = sorted(os.listdir(runs))
    except OSError:
        return [], {}, [{"source": runs, "reason": "no worker usage directory"}]
    for name in names:
        path = os.path.join(runs, name, "tokens.json")
        origin = {"source": path}
        try:
            # This only prunes immutable old completed artifacts. It never
            # supplies an observation or event timestamp for a measurement.
            if os.path.getmtime(path) < since.timestamp():
                continue
            with open(path, encoding="utf-8") as stream:
                body = json.load(stream)
            origin.update({"episode": body.get("coordinator_turn"),
                           "owner": body.get("coordinator"),
                           "state": body.get("coordinator_state")})
            records = body.get("sessions")
            if not isinstance(records, list):
                raise ValueError("no worker sessions")
            for record in records:
                label = record.get("name")
                model = record.get("requested_model") or record.get("model")
                if (not isinstance(label, str)
                        or os.path.basename(label) != label
                        or not isinstance(model, str)):
                    raise ValueError("invalid worker identity")
                source = path + "#" + label
                if record.get("backend") != "opencode":
                    issues.append(dict(origin, source=source,
                                       reason="worker timing is not stamped"))
                    continue
                events = []
                raw = os.path.join(runs, name, label + ".jsonl")
                for event in _events(raw):
                    if event.get("type") not in ("step_start", "step_finish"):
                        continue
                    stamp = _seconds(event)
                    read = _reads(event)
                    if (stamp is None or read is None
                            or stamp > now.timestamp()):
                        raise ValueError("invalid worker step")
                    events.append((stamp, "finish" if event["type"] ==
                                   "step_finish" else "start", read))
                if (not events or max(row[0] for row in events)
                        < since.timestamp()):
                    continue
                count = record.get("usage", {}).get("cache_read_tokens")
                duration = record.get("duration_s")
                if (not reservations.points(count)
                        or not reservations.points(duration) or duration <= 0
                        or count != sum(row[2] for row in events)):
                    raise ValueError("inconsistent worker usage or service")
                pools = sorted({pool["name"] for pool in pools_of_model(model)})
                for pool in pools:
                    logs.setdefault(pool, {})[source] = events
                workers.append({"parent": body.get("coordinator_turn"),
                    "owner": body.get("coordinator"),
                    "state": body.get("coordinator_state"), "model": model,
                    "pools": pools, "reads": count, "service_seconds": duration,
                    "ended_at": _iso(max(row[0] for row in events)),
                    "source": source})
        except (OSError, ValueError, TypeError, AttributeError):
            issues.append(dict(origin, reason="incomplete worker usage"))
    return workers, logs, issues


def measure(episodes, workers, rates, now, issues=()):
    """{"samples", "uncertain"}: each funding episode with its attributed
    worker usage and measured pool `rates` priced per completed worker
    session, or, when any of that evidence is missing, inconsistent, from
    the future or not representable, an uncertain entry with the reason;
    no cost is invented for an episode the evidence does not price."""
    samples = []
    uncertain = list(issues)
    identities = [episode["id"] for episode in episodes]
    for episode in episodes:
        problem = None
        selected = [worker for worker in workers
                    if worker.get("parent") == episode["id"]
                    and worker.get("state") == episode["state"]
                    and worker.get("owner") == episode["owner"]]
        if any(issue.get("episode") == episode["id"] for issue in issues):
            problem = "incomplete dependent episode evidence"
        elif identities.count(episode["id"]) != 1:
            problem = "duplicate funding episode identity"
        elif not selected:
            problem = "no attributed dependent usage"
        elif not episode["pools"] or not selected[0]["pools"]:
            problem = "unknown coordinator or dependent pools"
        elif len({row["model"] for row in selected}) != 1:
            problem = "mixed worker profiles have no cost apportionment"
        elif len({tuple(row["pools"]) for row in selected}) != 1:
            problem = "inconsistent co-drawn worker pools"
        elif len({row["source"] for row in selected}) != len(selected):
            problem = "duplicate worker usage source"
        elif any(not reservations.points(row.get("reads"))
                 or not reservations.points(row.get("service_seconds"))
                 or row["service_seconds"] <= 0
                 for row in selected + [episode]):
            problem = "unknown reads or service envelope"
        else:
            try:
                if any(reservations.instant(row["ended_at"]) > now
                       for row in selected + [episode]):
                    problem = "future episode or worker usage"
            except (KeyError, ValueError, TypeError, AttributeError):
                problem = "invalid usage observation time"
        pools = set(episode["pools"])
        if selected:
            pools.update(selected[0]["pools"])
        if problem is None and any(not reservations.points(
                rates.get(pool, {}).get("points_per_read")) for pool in pools):
            problem = "missing measured pool rate"
        if problem:
            uncertain.append({"episode": episode["id"],
                              "owner": episode["owner"],
                              "reason": problem, "source": episode["source"]})
            continue
        units = len(selected)
        coordinator = {pool: episode["reads"] * rates[pool]["points_per_read"]
                       for pool in episode["pools"]}
        worker = {pool: sum(row["reads"] for row in selected)
                  * rates[pool]["points_per_read"]
                  for pool in selected[0]["pools"]}
        if any(not reservations.points(cost) for cost in
               list(coordinator.values()) + list(worker.values())):
            uncertain.append({"episode": episode["id"],
                              "owner": episode["owner"],
                              "reason": "unrepresentable funding arithmetic",
                              "source": episode["source"]})
            continue
        ratios = {pool: {dependent: cost / spent if spent > 0 else None
                        for dependent, spent in worker.items()}
                  for pool, cost in coordinator.items()}
        if any(not reservations.points(ratio) for values in ratios.values()
               for ratio in values.values() if ratio is not None):
            uncertain.append({"episode": episode["id"],
                              "owner": episode["owner"],
                              "reason": "unrepresentable funding ratio "
                              "arithmetic",
                              "source": episode["source"]})
            continue
        samples.append({
            "episode": episode["id"], "owner": episode["owner"],
            "coordinator_state": episode["state"],
            "coordinator_model": episode.get("coordinator_model"),
            "model": selected[0]["model"],
            "unit": "completed worker session", "units": units,
            "coordinator_points_per_unit": {
                pool: cost / units for pool, cost in coordinator.items()},
            "worker_costs": {pool: cost / units
                             for pool, cost in worker.items()},
            "points_per_dependent_point": ratios,
            "coordinator_seconds_per_unit": episode["service_seconds"] / units,
            "worker_service_seconds": max(row["service_seconds"]
                                          for row in selected),
            "observed_at": max((row["ended_at"]
                                for row in selected + [episode]),
                               key=reservations.instant),
            "read_at": now.isoformat(),
            "source": episode["source"],
            "worker_sources": [row["source"] for row in selected],
            "rates": {pool: {"points_per_read": rates[pool]["points_per_read"]}
                      for pool in sorted(pools)},
        })
    return {"samples": samples, "uncertain": uncertain}
