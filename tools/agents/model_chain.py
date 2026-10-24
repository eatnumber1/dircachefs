# SPDX-License-Identifier: MIT
"""Model chains for the dcfs agent roles (plan step 25.85).

A chain is, for one role, an ordered list of `provider/model#variant`, first
choice first. `pick ROLE` prints the first one that is available; `exhausted`,
`clear` and `from-error` keep the availability state; `show` prints every
chain. The chain file is each user's own, outside the repository (see
docs/plan/orchestrator.md, "Model chains", and tools/agents/README.md).

Two provider names are foreman's own routes: `agy/MODEL` runs on the agy CLI
(Gemini; the level is in the model name, so no `#variant`) and
`max/MODEL[#EFFORT]` on the claude CLI (the Claude subscription; the variant is
claude's effort, and without it claude's default applies). Any other provider
is an OpenCode provider and runs on foreman's `opencode` backend. The
command `foreman-args ENTRY` prints the foreman flags for an entry.

A chain entry of the `opencode-go` provider is also skipped by `pick` while a
window of the Go plan (five-hour, week, month) is used up, read from OpenCode's
console at that moment (opencode_go.py); when the meter cannot be read, `pick`
says why on stderr and goes by the marks alone.

Exit codes: 0 done, 2 usage or configuration error, 3 `pick` found the whole
chain exhausted, 4 `from-error` marked nothing.
"""

import argparse
import collections
import datetime
import json
import os
import re
import sys
import tempfile
import tomllib

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import opencode_go  # noqa: E402

ROLES = (
    "dcfs-mechanical",
    "dcfs-implementer",
    "dcfs-investigator",
    "dcfs-protocol",
    "dcfs-reviewer",
    "dcfs-style-reviewer",
    "dcfs-researcher",
    "dcfs-fact-checker",
    "clerk",
    "survey",
)

# The provider of the OpenCode Go plan, whose windows the console reports.
GO_PROVIDER = "opencode-go"

PROVIDER_KINDS = ("free", "local", "paid", "subscription")

# The provider names that are foreman's routes rather than OpenCode providers.
# A weekly quota is one pool per account per route, so a mark on the name is
# that route's pool (survey docs/plan/notes/model-chain-backends-2026-10-22.md).
AGY_ROUTE = "agy"
MAX_ROUTE = "max"
ROUTES = (AGY_ROUTE, MAX_ROUTE)
ROUTE_KIND = "subscription"

# `foreman.py --effort`: "Effort level passed to the claude CLI (low, medium,
# high, xhigh, max)", also tools/agents/README.md, foreman "Claude backend".
CLAUDE_EFFORTS = ("low", "medium", "high", "xhigh", "max")

EXIT_OK = 0
EXIT_ERROR = 2
EXIT_EXHAUSTED = 3
EXIT_NOTHING_MARKED = 4

MODEL_SPEC = re.compile(r"^[A-Za-z0-9_.-]+/[^\s#]+(#[A-Za-z0-9_-]+)?$")
PROVIDER_NAME = re.compile(r"^[A-Za-z0-9_.-]+$")
HOUR = datetime.timedelta(hours=1)
# OpenCode caps its own retry delay at 15 minutes (the `o_` constant in the
# 2.1.2 binary, survey docs/plan/notes/25.90-survey-2026-10-22.md); a longer
# Retry-After still marks the model only that long, and a new failure
# re-marks it.
MAX_RETRY_AFTER_MS = 15 * 60 * 1000

ErrorPattern = collections.namedtuple(
    "ErrorPattern",
    ["regex", "scope", "until", "reason", "source", "uses_retry_after"],
    defaults=(False,),
)
ErrorClass = collections.namedtuple("ErrorClass", ["scope", "until", "reason"])

# One table of the error messages that mean "this model or provider cannot be
# used now". `until` is "midnight" (next UTC midnight), "cleared" (until the
# user clears it) or a timedelta. `uses_retry_after` lets the provider's own
# wait, when the error carries one, replace a timedelta. The first matching
# row wins.
ERROR_PATTERNS = (
    ErrorPattern(
        re.compile(r"free usage limit reached", re.I),
        "provider",
        "midnight",
        "free usage cap",
        # The wording is as reported by OpenCode on 2026-10-21 (maintainer's
        # report; the repo does not record it). That the free models share
        # one daily cap per account is docs/plan/log.md, 2026-10-21 entry on
        # the model trial (clerk batch 61). The cap resets at UTC midnight.
        'OpenCode, "Free usage limit reached", as reported by OpenCode on '
        "2026-10-21 (maintainer's report); docs/plan/log.md, 2026-10-21, "
        "clerk batch 61: the free models share one daily cap per account",
    ),
    ErrorPattern(
        re.compile(r"credit balance is too low", re.I),
        "provider",
        "cleared",
        "credit balance is too low",
        # Credit is a grant that runs out; only the user knows when it is
        # topped up, so the mark stays until `clear`.
        'Claude Code error reference, "Credit balance is too low" '
        "(https://code.claude.com/docs/en/errors)",
    ),
    ErrorPattern(
        re.compile(r"invalid api key", re.I),
        "provider",
        HOUR,
        "invalid API key (maybe a client fault)",
        # One hour, not until cleared: OpenCode prints this text for client
        # faults too while the account is fine, so a long mark could hide a
        # working provider. A key that really is bad fails again after the
        # hour and is re-marked (the orchestrator's ruling on the 25.85
        # review, 2026-10-22). The error has no Retry-After to read: the
        # key is not rate limited.
        'OpenCode "Invalid API Key": '
        "https://github.com/anomalyco/opencode/issues/20993",
    ),
    ErrorPattern(
        re.compile(
            r"\b(?:HTTP(?:/[\d.]+)?|status(?: code)?)[\s:=]*429\b"
            r"|\b429 Too Many Requests\b"
            r"|RESOURCE_EXHAUSTED"
            r"|\brate[ _-]?limit(?:ed|s)?\b",
            re.I,
        ),
        "model",
        HOUR,
        "rate limited (HTTP 429)",
        # With no wait in the error the hour is a guess: the model is tried
        # again after it, and a new failure re-marks it; Anthropic's
        # spend-cap 429 never carries Retry-After, so it ends up here. A
        # wait OpenCode passes on (retryAfterMs, from a Retry-After or
        # retry-after-ms header) is used instead, capped at MAX_RETRY_AFTER_MS
        # (russ, 2026-10-22: "although if there's a way to query the credit
        # reset time, do that instead."). A bare "429" (a line number, a
        # count) does not match.
        "HTTP 429; agy's 429 RESOURCE_EXHAUSTED (tools/agents/README.md, "
        'foreman "Known issue"); retryAfterMs: '
        "docs/plan/notes/25.90-survey-2026-10-22.md",
        True,
    ),
)


class ChainError(Exception):
    """A problem with the chain file or the state file, ready to print."""


class EntryError(ValueError):
    """A chain entry that is not valid; str(e) completes the sentence
    "ENTRY ..." in the message."""


Chains = collections.namedtuple("Chains", ["roles", "providers"])
Entry = collections.namedtuple("Entry", ["backend", "model", "effort"])
Role = collections.namedtuple("Role", ["models", "non_deciding"])


def format_time(when):
    """Returns `when` as `YYYY-MM-DDTHH:MM:SSZ` (UTC)."""
    return when.astimezone(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def parse_time(text):
    """Parses an ISO 8601 time; a time without an offset is UTC."""
    try:
        when = datetime.datetime.fromisoformat(text.replace("Z", "+00:00"))
    except ValueError as e:
        raise ValueError(f"not a time: {text!r}") from e
    if when.tzinfo is None:
        when = when.replace(tzinfo=datetime.timezone.utc)
    return when


def next_utc_midnight(now):
    """Returns the first UTC midnight after `now`."""
    day = now.astimezone(datetime.timezone.utc).date()
    return datetime.datetime.combine(
        day + datetime.timedelta(days=1),
        datetime.time(),
        tzinfo=datetime.timezone.utc,
    )


def parse_when(text, now):
    """Parses --until: a time, `next-utc-midnight`, `+N{m,h,d}`, `cleared`.

    Returns None for `cleared`: the mark stays until it is cleared. Raises
    ValueError for anything else that is not a time, including one too far
    away to represent.
    """
    if text == "cleared":
        return None
    if text == "next-utc-midnight":
        return next_utc_midnight(now)
    m = re.fullmatch(r"\+(\d+)([mhd])", text)
    if m:
        unit = {"m": "minutes", "h": "hours", "d": "days"}[m.group(2)]
        try:
            return now + datetime.timedelta(**{unit: int(m.group(1))})
        except OverflowError as e:
            raise ValueError(f"too far away: {text!r}") from e
    return parse_time(text)


def chains_path(flag, environ):
    """The chain file: --chains, else $DCFS_MODEL_CHAINS, else the default."""
    if flag:
        return flag
    if environ.get("DCFS_MODEL_CHAINS"):
        return environ["DCFS_MODEL_CHAINS"]
    home = environ.get("HOME", "/")
    return os.path.join(home, ".config", "dcfs", "model_chains.toml")


def state_path(flag, environ):
    """The state file: --state, else $DCFS_MODEL_AVAILABILITY, else default."""
    if flag:
        return flag
    if environ.get("DCFS_MODEL_AVAILABILITY"):
        return environ["DCFS_MODEL_AVAILABILITY"]
    home = environ.get("HOME", "/")
    return os.path.join(home, ".cache", "dcfs", "model_availability.json")


def _key(name):
    """A line that starts a key `name` (also the head of a dotted key)."""
    return rf"^\s*[\"']?{re.escape(name)}[\"']?\s*[.=]"


def _header(name):
    """A line that is the table header `[name]`."""
    return rf"^\s*\[+\s*[\"']?{re.escape(name)}[\"']?\s*[\].]"


def _quoted(text):
    return re.escape(f'"{text}"')


def _find_line(text, patterns, start=1):
    """The first line from `start` that matches a pattern, trying them in
    order; `start`, the table's own line, when none does."""
    lines = text.splitlines()
    matches = (
        number
        for pattern in patterns
        for number in range(start, len(lines) + 1)
        if re.search(pattern, lines[number - 1])
    )
    return next(matches, start)


def _fail(path, text, message, table, *patterns):
    """Raises ChainError at the line of the first pattern within `table`
    (a table name, whose line the search starts from) or the whole file."""
    start = 1
    if table is not None:
        start = _find_line(text, (_header(table), _key(table)))
    line = _find_line(text, patterns, start)
    raise ChainError(f"{path}:{line}: {message}")


def reserved_case(provider):
    """Whether provider is a route name in the wrong case."""
    return provider.lower() in ROUTES and provider not in ROUTES


def parse_entry(entry):
    """Returns the Entry (foreman --backend, --model, --effort) of a chain
    entry, or raises EntryError.

    `agy/M` is the agy backend and takes no variant; `max/M[#E]` is the claude
    backend with claude's effort E; any other provider/model[#variant] is
    foreman's opencode backend, which takes the entry whole as `--model`, a
    `#variant` included, since it has no separate variant flag
    (tools/agents/README.md, foreman "OpenCode backend").
    """
    if not isinstance(entry, str) or not MODEL_SPEC.match(entry):
        raise EntryError("is not provider/model#variant")
    name, _, variant = entry.partition("#")
    provider, _, model = name.partition("/")
    route = provider.lower()
    if reserved_case(provider):
        raise EntryError(
            f"has provider {provider!r}, a reserved route name: write "
            f"{route!r} for the route; no OpenCode provider has that name"
        )
    if provider == AGY_ROUTE:
        if variant:
            raise EntryError(
                f"has variant {variant!r}: agy takes no #variant, the level "
                "is in the model name (for example gemini-3.8-flash-high)"
            )
        return Entry("agy", model, None)
    if provider == MAX_ROUTE:
        if variant and variant not in CLAUDE_EFFORTS:
            raise EntryError(
                f"has effort {variant!r}, want one of "
                + ", ".join(CLAUDE_EFFORTS)
            )
        return Entry("claude", model, variant or None)
    return Entry("opencode", entry, None)


def _model_list(path, text, role, table, key):
    """Returns table[key] (default empty) checked as model specs."""
    models = table.get(key, [])
    if not isinstance(models, list):
        _fail(
            path,
            text,
            f"[{role}] {key} must be a list of strings",
            role,
            _key(key),
            _key(role),
        )
    for model in models:
        try:
            parse_entry(model)
        except EntryError as e:
            _fail(
                path,
                text,
                f"[{role}] {key}: {model!r} {e}",
                role,
                _quoted(model) if isinstance(model, str) else _key(key),
                _key(key),
                _key(role),
            )
    return tuple(models)


def parse_chains(text, path):
    """Parses and checks the chain file's text; `path` is for messages."""
    try:
        data = tomllib.loads(text)
    except tomllib.TOMLDecodeError as e:
        raise ChainError(f"{path}: {e}") from e
    providers = {}
    roles = {}
    for name, table in data.items():
        if name != "providers" and name not in ROLES:
            _fail(
                path,
                text,
                f"unknown role {name!r}; roles are " + ", ".join(ROLES),
                None,
                _header(name),
                _key(name),
            )
        if not isinstance(table, dict):
            _fail(
                path,
                text,
                f"[{name}] must be a table, not {type(table).__name__}",
                None,
                _header(name),
                _key(name),
            )
        if name == "providers":
            for provider, kind in table.items():
                if reserved_case(provider):
                    _fail(
                        path,
                        text,
                        f"provider {provider!r} is a reserved route name; "
                        f"write {provider.lower()!r}",
                        name,
                        _key(provider),
                        _key(name),
                    )
                if provider in ROUTES and kind != ROUTE_KIND:
                    _fail(
                        path,
                        text,
                        f"provider {provider!r} has kind {kind!r}, want "
                        f"{ROUTE_KIND!r}: it is a foreman route's weekly pool",
                        name,
                        _key(provider),
                        _key(name),
                    )
                if kind not in PROVIDER_KINDS:
                    _fail(
                        path,
                        text,
                        f"provider {provider!r} has kind {kind!r}, want one "
                        "of " + ", ".join(PROVIDER_KINDS),
                        name,
                        _key(provider),
                        _key(name),
                    )
                providers[provider] = kind
            continue
        for key in table:
            if key not in ("models", "non_deciding"):
                _fail(
                    path,
                    text,
                    f"[{name}] has unknown key {key!r}",
                    name,
                    _key(key),
                    _key(name),
                )
        models = _model_list(path, text, name, table, "models")
        if not models:
            _fail(
                path,
                text,
                f"[{name}] lists no models",
                name,
                _key("models"),
                _key(name),
            )
        roles[name] = Role(
            models, _model_list(path, text, name, table, "non_deciding")
        )
    return Chains(roles, providers)


def load_chains(path):
    try:
        with open(path, encoding="utf-8") as f:
            text = f.read()
    except (OSError, ValueError) as e:
        raise ChainError(f"cannot read chain file {path}: {e}") from e
    return parse_chains(text, path)


def provider_of(model):
    return model.split("/", 1)[0]


def provider_kind(chains, provider):
    """The kind of `provider`: a route is always a subscription pool, any
    other provider is what `[providers]` says, else paid."""
    if provider in ROUTES:
        return ROUTE_KIND
    return chains.providers.get(provider, "paid")


class Availability:
    """The marks: {key: {"until": ISO time or None, "reason": str}}."""

    def __init__(self, path):
        self.path = path
        self.marks = {}
        try:
            with open(path, encoding="utf-8") as f:
                data = json.load(f)
        except FileNotFoundError:
            return
        except (OSError, ValueError) as e:
            raise ChainError(f"cannot read state file {path}: {e}") from e
        marks = data.get("marks") if isinstance(data, dict) else None
        if not isinstance(marks, dict):
            raise ChainError(f'state file {path}: no "marks" object')
        for key, mark in marks.items():
            self._check(key, mark)
        self.marks = marks

    def _check(self, key, mark):
        problem = None
        if not isinstance(mark, dict):
            problem = "is not an object"
        elif not isinstance(mark.get("reason"), str):
            problem = "has no string reason"
        elif "until" not in mark:
            problem = "has no until (a time, or null for until cleared)"
        elif mark["until"] is not None:
            try:
                parse_time(mark["until"])
            except (ValueError, AttributeError, TypeError):
                problem = f"has until {mark['until']!r}, not a time or null"
        if problem:
            raise ChainError(f"state file {self.path}: mark {key!r} {problem}")

    def save(self):
        directory = os.path.dirname(self.path) or "."
        temp = None
        try:
            os.makedirs(directory, exist_ok=True)
            fd, temp = tempfile.mkstemp(dir=directory, prefix=".availability-")
            with os.fdopen(fd, "w", encoding="utf-8") as f:
                json.dump({"marks": self.marks}, f, indent=2, sort_keys=True)
                f.write("\n")
            os.replace(temp, self.path)
        except OSError as e:
            raise ChainError(f"cannot write state file {self.path}: {e}") from e
        finally:
            if temp is not None and os.path.exists(temp):
                os.unlink(temp)

    def mark(self, key, until, reason):
        self.marks[key] = {
            "until": None if until is None else format_time(until),
            "reason": reason,
        }
        self.save()

    def blocking(self, model, now):
        """Returns (key, mark) of a live mark covering `model`, or None.

        A mark on the provider, on `provider/model` (every variant) or on
        the full `provider/model#variant` covers it. A mark is live until its
        time; an expired one is only compared with the clock, never removed
        by a timer.
        """
        for key in (provider_of(model), model.split("#", 1)[0], model):
            mark = self.marks.get(key)
            if mark is None:
                continue
            if mark["until"] is None or parse_time(mark["until"]) > now:
                return key, mark
        return None


def describe_mark(key, mark):
    until = mark["until"]
    when = "until cleared" if until is None else f"until {until}"
    return f"{key} {when} ({mark['reason']})"


def classify_error(text, now, retry_after_ms=None):
    """Returns an ErrorClass for an availability error message, else None.

    `retry_after_ms` is OpenCode's retryAfterMs, if the error had one. A row
    that uses it marks until now plus that wait, capped; a zero or negative
    wait is not a reset time, so the row's own time stands.
    """
    for pattern in ERROR_PATTERNS:
        if pattern.regex.search(text):
            if pattern.until == "midnight":
                until = next_utc_midnight(now)
            elif pattern.until == "cleared":
                until = None
            elif pattern.uses_retry_after and (retry_after_ms or 0) > 0:
                wait_ms = min(retry_after_ms, MAX_RETRY_AFTER_MS)
                until = now + datetime.timedelta(milliseconds=wait_ms)
            else:
                until = now + pattern.until
            return ErrorClass(pattern.scope, until, pattern.reason)
    return None


class GoGate:
    """Skips an `opencode-go` entry whose window is used up.

    The meter varies, so it is read when the first Go entry of a pick is
    reached, and only then: a pick that never reaches one does not touch the
    network. A meter that cannot be read says why once and blocks nothing,
    which is how `pick` behaved before the meter was read. A window used up
    gates the entry as it would any other: nothing public says the account's
    balance (Extra Usage) pays past it.
    """

    def __init__(self, read, err):
        self.read = read
        self.err = err
        self.status = None
        self.asked = False

    def fail(self, why):
        self.err.write(
            f"pick: cannot read the Go meter, not checking its windows: {why}\n"
        )

    def blocking(self, model):
        """Why `model` cannot be used now, or None."""
        if provider_of(model) != GO_PROVIDER:
            return None
        if not self.asked:
            self.asked = True
            try:
                self.status = self.read()
            except opencode_go.GoMeterError as e:
                self.fail(str(e))
            except Exception as e:
                # The one boundary where pick must not fall over: a reader
                # that breaks in a way GoMeterError does not name still lets
                # pick go by the marks. Only the type is said, since the
                # text of an exception from the standard library may quote
                # the credential (http.client does).
                self.fail(type(e).__name__)
        if self.status is None:
            return None
        used_up = [
            f"{GO_PROVIDER} {opencode_go.WINDOW_LABELS[w.name]} window used "
            f"up, resets {format_time(w.resets)}"
            for w in self.status.windows.values()
            if w.used_up
        ]
        return "; ".join(used_up) or None


def cmd_pick(args, chains, avail, now, out, err, go_meter):
    if args.role not in ROLES:
        err.write(f"unknown role {args.role!r}; roles are {', '.join(ROLES)}\n")
        return EXIT_ERROR
    role = chains.roles.get(args.role)
    if role is None:
        err.write(f"the chain file has no chain for role {args.role}\n")
        return EXIT_ERROR
    skipped = []
    go = GoGate(go_meter, err)
    for model in role.models:
        blocked = avail.blocking(model, now)
        if blocked is None:
            used_up = go.blocking(model)
            if used_up is not None:
                skipped.append(f"{model} ({used_up})")
                continue
            if skipped:
                err.write("pick: skipped " + "; ".join(skipped) + "\n")
            out.write(model + "\n")
            for extra in role.non_deciding:
                if (avail.blocking(extra, now) is None
                        and go.blocking(extra) is None):
                    out.write(f"non-deciding {extra}\n")
            return EXIT_OK
        skipped.append(f"{model} ({describe_mark(*blocked)})")
    err.write(
        f"role {args.role}: every model in its chain is exhausted; stop and "
        "report, do not substitute a weaker model\n  "
        + "\n  ".join(skipped)
        + "\n"
    )
    return EXIT_EXHAUSTED


def cmd_show(chains, avail, now, out):
    for name in ROLES:
        role = chains.roles.get(name)
        out.write(f"{name}:\n")
        if role is None:
            out.write("  (no chain)\n")
            continue
        entries = [("", m) for m in role.models] + [
            ("non-deciding ", m) for m in role.non_deciding
        ]
        for number, (label, model) in enumerate(entries, 1):
            kind = provider_kind(chains, provider_of(model))
            blocked = avail.blocking(model, now)
            state = "available"
            if blocked is not None:
                state = "exhausted " + describe_mark(*blocked)
            out.write(f"  {number}. {label}{model} [{kind}] {state}\n")
    return EXIT_OK


def cmd_exhausted(args, avail, now, out, err):
    if not (PROVIDER_NAME.match(args.target) or MODEL_SPEC.match(args.target)):
        err.write(
            f"{args.target!r} is neither a provider nor "
            "provider/model[#variant]\n"
        )
        return EXIT_ERROR
    try:
        until = parse_when(args.until, now)
    except ValueError as e:
        err.write(f"--until: {e}\n")
        return EXIT_ERROR
    avail.mark(args.target, until, args.reason)
    mark = avail.marks[args.target]
    out.write(f"marked {describe_mark(args.target, mark)}\n")
    return EXIT_OK


def cmd_clear(args, avail, out):
    if args.target in avail.marks:
        del avail.marks[args.target]
        avail.save()
        out.write(f"cleared {args.target}\n")
    else:
        out.write(f"{args.target} was not marked\n")
    return EXIT_OK


def cmd_foreman_args(args, out, err):
    try:
        entry = parse_entry(args.entry)
    except EntryError as e:
        err.write(f"foreman-args: {args.entry!r} {e}\n")
        return EXIT_ERROR
    out.write(f"--backend {entry.backend}\n--model {entry.model}\n")
    if entry.effort:
        out.write(f"--effort {entry.effort}\n")
    return EXIT_OK


def cmd_from_error(args, chains, avail, now, out):
    found = classify_error(args.text, now, args.retry_after_ms)
    if found is None:
        out.write("not an availability error\n")
        return EXIT_NOTHING_MARKED
    until = "until cleared"
    if found.until is not None:
        until = "until " + format_time(found.until)
    if args.model is None:
        out.write(
            f"would exhaust ({found.scope}) {until}: {found.reason} "
            "(pass --model to mark)\n"
        )
        return EXIT_OK
    provider = provider_of(args.model)
    if chains.providers.get(provider) == "local":
        out.write(f"{provider} is local and queues: not marked\n")
        return EXIT_NOTHING_MARKED
    target = args.model if found.scope == "model" else provider
    avail.mark(target, found.until, found.reason)
    out.write(f"exhausted {target} {until}: {found.reason}\n")
    return EXIT_OK


def build_parser():
    parser = argparse.ArgumentParser(description="Model chains for dcfs roles")
    parser.add_argument("--chains", help="chain file (default: see README)")
    parser.add_argument("--state", help="availability state file")
    sub = parser.add_subparsers(dest="command", required=True)
    pick = sub.add_parser("pick", help="print the first available model")
    pick.add_argument("role")
    exhausted = sub.add_parser("exhausted", help="mark a provider or model")
    exhausted.add_argument(
        "target", help="PROVIDER or PROVIDER/MODEL[#VARIANT]"
    )
    exhausted.add_argument(
        "--until",
        required=True,
        help="ISO time, next-utc-midnight, +N{m,h,d} or cleared",
    )
    exhausted.add_argument("--reason", required=True)
    clear = sub.add_parser("clear", help="unmark a provider or model")
    clear.add_argument("target")
    sub.add_parser("show", help="print every chain with availability")
    foreman_args = sub.add_parser(
        "foreman-args", help="print the foreman flags for a chain entry"
    )
    foreman_args.add_argument("entry", help="PROVIDER/MODEL[#VARIANT]")
    from_error = sub.add_parser(
        "from-error", help="classify an error message, optionally mark"
    )
    from_error.add_argument("--model", help="the model that failed: mark it")
    from_error.add_argument(
        "--retry-after-ms",
        type=int,
        help="the error's retryAfterMs, if it has one: marks a 429 that long",
    )
    from_error.add_argument("text")
    return parser


def main(
    argv, stdout=None, stderr=None, clock=None, environ=None, go_meter=None
):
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
    now = clock()
    go_meter = go_meter or (
        lambda: opencode_go.read_status(
            opencode_go.db_path(environ.get("HOME", "/"))
        )
    )
    # foreman-args maps one entry and reads neither file, so a broken state
    # or chain file cannot stop a dispatch.
    if args.command == "foreman-args":
        return cmd_foreman_args(args, out, err)
    try:
        avail = Availability(state_path(args.state, environ))
        if args.command == "clear":
            return cmd_clear(args, avail, out)
        if args.command == "exhausted":
            return cmd_exhausted(args, avail, now, out, err)
        chains = load_chains(chains_path(args.chains, environ))
        if args.command == "pick":
            return cmd_pick(args, chains, avail, now, out, err, go_meter)
        if args.command == "show":
            return cmd_show(chains, avail, now, out)
        return cmd_from_error(args, chains, avail, now, out)
    except ChainError as e:
        err.write(f"{e}\n")
        return EXIT_ERROR


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
