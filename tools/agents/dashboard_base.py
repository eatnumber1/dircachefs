# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""What the dashboard and the cost model both read: times, the plan's files.

The parsers of the dispatch ledger, the review findings and the plan README's
Queue, the names of steps and models, and the sources of the weekly meters'
figures. They read no state and run no command, and so sit below
dashboard.py, which collects and draws, and below pool_price.py and
cost_data.py, which dashboard.py draws.
"""

import datetime
import os
import re
import sys

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_lanes as lanes  # noqa: E402
import model_chain  # noqa: E402
import review_findings  # noqa: E402

UTC = datetime.timezone.utc

# The days of a weekly, a monthly and a daily pool's window. A daily pool's
# day is Cloudflare's UTC day (tools/agents/config/pools.toml, the Workers AI
# pool's citation).
DEFAULT_WINDOW_DAYS = {"weekly": 7, "monthly": 30, "daily": 1}
# The most steps a range such as "25.72 to 25.74" is taken to name: a chosen
# limit with no outside source.
MAX_RANGE = 50
# What a row that records no model is listed under.
NO_MODEL = "(model not recorded)"
# A ledger verdict that says the step merged.
MERGED = re.compile(r"merge", re.IGNORECASE)
# A step's number, with its letter: 25.93, 25.73a.
STEP_ID = re.compile(r"\d+\.\d+[a-z]?")
# A step as the dashboard names one: 25.63, 25.73a, 25.27-0, 25.83 S2.
STEP_REF = re.compile(r"(\d+)\.(\d+)([a-z]?)(-(?!\d+\.)\w+)?( S\d+)?")
# The plan README's Queue: a numbered item, a group heading, and the words
# that say an item is queued or done.
QUEUE_ITEM = re.compile(r"^(\d+[a-z]?\d*(?:-\d+)?)\.\s+(.*)$")
GROUP = re.compile(r"^(M\d+(?:\.\d+)?)\b")
QUEUED = re.compile(r"(?:Queued|Not started)\.?$", re.IGNORECASE)
DONE_EARLY = re.compile(r"^.{0,150}\bdone\b", re.DOTALL)
DONE_LAST = re.compile(r"\. (?:Done|Merged)\b[^\n]*$")
# The files the weekly meters' figures come from, as the dashboard names them.
WEEK_SOURCE = "~/.cache/dcfs-dashboard/budget.json"
POOLS_HISTORY_SOURCE = "~/.cache/dcfs-dashboard/pools_history.json"
QUOTA_SOURCE = "~/.cache/dcfs-dashboard/quota.json"
USAGE_SOURCE = "~/.cache/dcfs/foreman-runs/*/usage.{before,after}"
LEDGER_SOURCE = "~/.cache/dcfs-dashboard/dispatch_ledger.tsv"
SHARE_SOURCES = [LEDGER_SOURCE, WEEK_SOURCE,
                 POOLS_HISTORY_SOURCE, USAGE_SOURCE, QUOTA_SOURCE]


def fmt(when):
    return when.astimezone(UTC).strftime("%Y-%m-%dT%H:%M:%SZ")


def parse_time(text):
    """An ISO time; one without an offset (a bare date) is UTC."""
    when = lanes.parse_iso_datetime(text)
    return when if when.tzinfo else when.replace(tzinfo=UTC)


def parse_tsv(text, name, required, on_bad_row=None):
    """The rows of a tab-separated ledger, each a dict by its header."""
    lines = text.split("\n")
    header = lines[0].split("\t")
    missing = [c for c in required if c not in header]
    if missing:
        raise ValueError("%s: the header lacks %s" % (name, ", ".join(missing)))
    rows = []
    for lineno, line in enumerate(lines[1:], 2):
        if not line.strip():
            continue
        fields = line.split("\t")
        if len(fields) != len(header):
            if on_bad_row is not None:
                on_bad_row(name, lineno, line, len(fields), len(header))
                continue
            raise ValueError("%s line %d: %d fields, want %d"
                             % (name, lineno, len(fields), len(header)))
        rows.append(dict(zip(header, fields)))
    return rows


def parse_findings(text, on_bad_row=None):
    return parse_tsv(text, "review findings",
                     review_findings.COLUMNS,
                     on_bad_row=on_bad_row)


def parse_ledger(text, on_bad_row=None):
    return parse_tsv(text, "dispatch-ledger.tsv", [
        "id", "dispatched", "step", "agent", "model", "rounds", "verdict",
        "notes", "tokens"],
        on_bad_row=on_bad_row)


def ledger_error(error, path):
    """The OSError that says what is wrong with the ledger file at `path`.

    The ledger is local state in the dashboard directory, so a fresh machine
    has none until the first dispatch: say where it should be. Any other
    failure (a directory, no permission) says it cannot be read, and why.
    """
    if isinstance(error, FileNotFoundError):
        return FileNotFoundError("no ledger at %s" % path)
    return OSError("cannot read the ledger at %s: %s"
                   % (path, error.strerror))


def outcome_kind(outcome):
    """open, fixed, rejected or decided: what became of a finding.

    The outcome column is free text (fixed/merged 1234abcd, moot: step
    cancelled, russ ruled ...); the leading words decide, as they are written.
    """
    text = outcome.strip().lower()
    if not text or re.match(r"open\b", text):
        return "open"
    if re.match(r"(rejected|dropped|not done|preference note|moot)\b", text):
        return "rejected"
    if re.match(r"(answered;\s*)?(fixed|merged|commit message corrected)\b",
                text):
        return "fixed"
    return "decided"


def model_name(spec):
    """claude-haiku-5-5 from anthropic/claude-haiku-5-5#low."""
    return spec.rsplit("/", 1)[-1].split("#", 1)[0].lower()


def stopped_pool(pools, model):
    """The pool of the model's provider if it is paused or exhausted."""
    pool = pools.get(model_chain.provider_of(model))
    if pool is not None and pool["status"] in ("paused", "exhausted"):
        return pool
    return None


def base_step(name):
    """25.93 from 25.93-review-r2 or 25.93-review; None if it is no step."""
    match = STEP_ID.match(name)
    return match.group(0) if match else None


def ledger_step(row):
    """The step a ledger row's work counts for: the one that delegated it
    (`parent=` in its notes), else its own; None if it names no step."""
    return base_step(lanes.ledger_parent(row) or row["step"])


def as_int(text):
    """The count in a ledger cell, or None where nobody recorded one."""
    return int(text) if text.strip().isdigit() else None


def merged_order(rows):
    """({step: its ledger rows}, the steps with a merged row, oldest first).

    A row belongs to `ledger_step`'s step. A step is as old as its last
    merged row.
    """
    by_step = {}
    last_merged = {}
    for index, row in enumerate(rows):
        step = ledger_step(row)
        if step:
            by_step.setdefault(step, []).append(row)
            if MERGED.match(row["verdict"]):
                last_merged[step] = index
    return by_step, sorted(last_merged, key=last_merged.get)


def step_key(step):
    """(1, 2, "a") for 1.2a: the plan's order."""
    found = re.match(r"(\d+)\.(\d+)([a-z]?)", step)
    return (int(found.group(1)), int(found.group(2)), found.group(3))


def entry_steps(text):
    """The steps a milestone or queue entry names before its parenthesis.

    A range ("25.72 to 25.74", "25.27a to d") and a group ("25.10a/b/c",
    "25.48 and 25.49") name each of their members.
    """
    head = text.split("(", 1)[0]
    found = []
    for match in STEP_REF.finditer(head):
        phase, number, letter, dash, space = match.groups()
        rest = head[match.end():]
        refs = [match.group(0)]
        if not (dash or space):
            base = "%s.%s" % (phase, number)
            if letter:
                group = re.match(r"((?:/[a-z])+)(?!\w)", rest)
                span = re.match(r" to ([a-z])\b", rest)
                if group:
                    refs += [base + c for c in group.group(1).split("/")[1:]]
                elif span and span.group(1) > letter:
                    refs = [base + chr(c) for c in range(
                        ord(letter), ord(span.group(1)) + 1)]
            else:
                span = re.match(r" to (\d+)\.(\d+)\b", rest)
                if span and span.group(1) == phase:
                    last = int(span.group(2))
                    if 0 <= last - int(number) < MAX_RANGE:
                        refs = ["%s.%d" % (phase, n)
                                for n in range(int(number), last + 1)]
        found += [r for r in refs if r not in found]
    return found


def queue_steps(text):
    """The steps a queue item leads with; none when it starts with prose."""
    if not STEP_REF.match(text):
        return []
    return entry_steps(text.split(":", 1)[0])


def section(text, title):
    """The lines under the `## title...` heading, up to the next `## `."""
    lines = text.splitlines()
    for start, line in enumerate(lines):
        if line.startswith("## " + title):
            for end in range(start + 1, len(lines)):
                if lines[end].startswith("## "):
                    return lines[start + 1:end]
            return lines[start + 1:]
    return None


def queue_state(text):
    text = text.strip()
    if QUEUED.search(text):
        return "queued"
    if DONE_EARLY.search(text) or DONE_LAST.search(text):
        return "done"
    return "unmarked"


def parse_queue(text):
    """The README's numbered queue, with each item's state.

    Returns {"items": [{id, group, text, state}], "notes": [...]}. An item's
    state comes from its status words only.
    """
    lines = section(text, "Queue")
    if lines is None:
        return {"items": [], "notes": ["the README has no Queue section"]}
    items = []
    group = ""
    current = None
    for line in lines:
        match = QUEUE_ITEM.match(line)
        if match:
            current = {"id": match.group(1), "group": group,
                       "text": match.group(2).strip()}
            items.append(current)
        elif line[:1].isspace() and line.strip() and current:
            current["text"] += " " + line.strip()
        else:
            current = None
            if line and not line[0].isspace():
                found = GROUP.match(line)
                group = found.group(1) if found else group
    for item in items:
        item["state"] = queue_state(item["text"])
    unmarked = sum(i["state"] == "unmarked" for i in items)
    notes = []
    if unmarked:
        notes.append(
            "%d of %d queue items have no status word (Queued, Done, ...) "
            "and are listed unmarked" % (unmarked, len(items)))
    return {"items": items, "notes": notes}


def elapsed_pct(pool, now):
    if not pool.get("window_start") or not pool.get("resets"):
        return None
    start = parse_time(pool["window_start"])
    span = (parse_time(pool["resets"]) - start).total_seconds()
    if span <= 0:
        return None
    return max(0.0, min(100.0, (now - start).total_seconds() / span * 100))
