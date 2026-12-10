# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Model chains for the dcfs agent roles (plan step 25.85).

A chain is, for one role, an ordered list of `provider/model#variant`, first
choice first. `pick ROLE` prints the first one that is available, or, for a
role whose chain declares `tiers`, the available one of least loss
(pick_cost.py; `pick --explain` shows the figures); `exhausted`, `clear` and
`from-error` keep the availability state; `show` prints every chain. The chain
file overlays the checked-in seed (see tools/agents/README.md).

Two provider names are foreman's own routes: `agy/MODEL` runs on the agy CLI
(Gemini; the level is in the model name, so no `#variant`) and
`max/MODEL[#EFFORT]` on the claude CLI (the Claude subscription; the variant is
claude's effort, and without it claude's default applies). `api/MODEL[#EFFORT]`
is foreman's `api` route, the claude CLI on the Anthropic API credit
(api_route.py), whose variant is claude's effort as on `max` (F1152). Any
other provider is an OpenCode provider and runs on foreman's `opencode`
backend. The command `foreman-args ENTRY [--role ROLE] [--review ROLE]` prints
the foreman flags for an entry; with --role ROLE it also prints --role
ROLE, so foreman runs the pick of that chain and refuses a --model that
isn't the pick (F1029, F1227); with --review the review flags of the
reviewer `pick ROLE` chooses, an `api/` entry included (foreman's API
review route).

A chain entry of the `opencode-go` provider is also skipped by `pick` while a
window of the Go plan (five-hour, week, month) is used up, read from OpenCode's
console at that moment (opencode_go.py); when the meter cannot be read, `pick`
says why on stderr and goes by the marks alone. `from-error` reads the same
meter for the plan's own quota refusal, and marks the provider until the
used-up window's reset.

An `openai` entry (Sol, ChatGPT Plus) is skipped the same way while the plan's
five-hour window or week is used up, read from the Codex usage endpoint at that
moment (codex_meter.py), and `from-error` marks `openai` until the reset that
meter gives for "The usage limit has been reached", which carries none.

Workers AI's daily-limit refusal marks its provider until the reset of the
day's neurons when the Workers AI meter (cloudflare_meter.py) shows them used
up, and marks nothing when the meter shows room, since foreman reads that
meter before every Workers AI job anyway.

The cost figures `pick` weighs are the dashboard's, cached in its state.json
(`plan.facts`); when they cannot be read `pick` says so on stderr, every
entry's loss is unknown, and the entries rank by the rest of pick_cost's order.
A role without `tiers` is decided by its order and does not read them.

`catalogue` lists the models the connected providers offer that no chain entry
and no screen record names; see tools/agents/README.md.

Exit codes: 0 done, 2 usage or configuration error, 3 `pick` found the whole
chain exhausted, 4 `from-error` marked nothing.
"""

import argparse
import collections
import datetime
import functools
import glob
import io
import json
import math
import os
import re
import subprocess
import sys
import tempfile
import tomllib

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import api_credit  # noqa: E402
import api_route  # noqa: E402
import cloudflare_meter as neuron_meter  # noqa: E402
import codex_meter as plus_meter  # noqa: E402
import opencode_go  # noqa: E402
import pick_cost  # noqa: E402


# Claude CLI aliases accepted by foreman's automatic backend selection.
CLAUDE_MODEL_ALIASES = ("haiku", "sonnet", "opus", "fable", "opusplan")


def choose_backend(backend, model):
    """The explicit backend, or the backend of the stripped model name.

    api/MODEL selects the Claude CLI on API credit; other provider/model
    names select OpenCode. Bare Claude names select the subscription CLI,
    and other bare names select agy.
    """
    model = model.strip()
    if backend != "auto":
        return backend
    if api_route.model_of(model):
        return "api"
    name = model.split("[")[0]
    if "/" in name:
        return "opencode"
    if name in CLAUDE_MODEL_ALIASES or name.startswith("claude-"):
        return "claude"
    return "agy"


def head_and_rest(source):
    """Split at the first `--`, keeping the separator with positionals.

    Only the head holds flags; launch flags must be inserted before rest.
    """
    if "--" in source:
        cut = source.index("--")
        return source[:cut], source[cut:]
    return list(source), []


def flag_values(argv, names):
    """The values of the flags `names` in `argv`, `--flag V` or `--flag=V`.

    Stops at the first `--`; a token after it is a positional.
    """
    return [value for value in _flag_values(argv, names) if value]


def flag_present_empty(argv, names):
    """Whether a named flag before `--` has an empty or blank value."""
    return any(not value.strip() for value in _flag_values(argv, names))


def _flag_values(argv, names):
    """Yield named flag values, including empty ones, before `--`."""
    for index, arg in enumerate(argv):
        if arg == "--":
            break
        name, equals, value = arg.partition("=")
        if name in names:
            value = value if equals else (
                argv[index + 1] if index + 1 < len(argv)
                and argv[index + 1] != "--" else "")
            yield value


ROLES = (
    "dcfs-mechanical",
    "dcfs-implementer",
    "dcfs-investigator",
    "dcfs-protocol",
    "dcfs-reviewer",
    "dcfs-style-reviewer",
    "dcfs-rules-reviewer",
    "dcfs-researcher",
    "dcfs-fact-checker",
    "clerk",
    "survey",
)

# The keys of a role's table.
ROLE_KEYS = ("models", "non_deciding", "tiers", "tier_penalty")

# The roles whose chain `models` are the deciding reviewers: the reviewers
# whose verdict gates a landing, so these are the jobs a perishable pool
# keeps a reserve for (cost_reserve.py). A reviewer's `non_deciding` models
# are not.
DECIDING_ROLES = ("dcfs-reviewer", "dcfs-style-reviewer",
                  "dcfs-rules-reviewer")

# The provider of the OpenCode Go plan, whose windows the console reports.
GO_PROVIDER = "opencode-go"

# The provider of Sol, whose ChatGPT Plus windows codex_meter.py reports.
CODEX_PROVIDER = "openai"

PROVIDER_KINDS = ("free", "local", "paid", "subscription")

# The provider names that are foreman's routes rather than OpenCode providers.
# A weekly quota is one pool per account per route, so a mark on the name is
# that route's pool (survey docs/plan/notes/model-chain-backends-2026-10-22.md).
AGY_ROUTE = "agy"
MAX_ROUTE = "max"
ROUTES = (AGY_ROUTE, MAX_ROUTE)
ROUTE_KIND = "subscription"
# foreman's API route: the claude CLI on the API credit, a credit and no
# subscription, so not one of ROUTES.
API_ROUTE = api_route.API_PREFIX.rstrip("/")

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
# The Go quota refusal names no window, and the meter can be unreadable just
# when the plan is exhausted, so the mark needs a wait of its own: the
# five-hour window is the plan's shortest (opencode_go.py, WINDOWS) and the
# first to run out, and it ends five hours after it began, so a used-up one
# never has five hours left to its reset: +5h is at or past it. A longer
# window that is really the one used up makes the mark end early and the
# next refusal re-mark, as the 429 row's hour already does.
GO_FALLBACK = datetime.timedelta(hours=5)
# The Plus refusal names no window and the meter can be unreadable just then;
# the five-hour window is the plan's shortest (codex_meter.py, WINDOW_LABELS),
# so the same reasoning as GO_FALLBACK gives the same wait.
CODEX_FALLBACK = GO_FALLBACK

ErrorPattern = collections.namedtuple(
    "ErrorPattern",
    ["regex", "scope", "until", "reason", "source", "uses_retry_after"],
    defaults=(False,),
)
ErrorClass = collections.namedtuple("ErrorClass", ["scope", "until", "reason"])

# One table of the error messages that mean "this model or provider cannot be
# used now". `until` is "midnight" (next UTC midnight), "cleared" (until the
# user clears it), "go-reset" (the reset of the Go window the meter shows
# used up), "codex-reset" (the same for the ChatGPT Plus windows),
# "cloudflare-reset" (the Workers AI day's, read the same way) or a
# timedelta. `uses_retry_after` lets the provider's own wait,
# when the error carries one, replace a timedelta. The first matching row
# wins.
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
        re.compile(r"used up your daily free allocation", re.I),
        "provider",
        "cloudflare-reset",
        "Workers AI daily free neurons used up",
        # Workers AI's answer once the account's 10,000 free neurons of the
        # day are spent, as c3-cf-glm-4.7-flash s05 got it on 2026-11-10
        # (an error event of type provider.rate-limit). The allowance resets
        # at 00:00 UTC (cloudflare_meter.py's docstring, which cites
        # Cloudflare's Workers AI pricing page), but the refusal can outlive
        # the day it was spent in, so the meter decides (cloudflare_reset).
        'Workers AI, "you have used up your daily free allocation of '
        '10,000 neurons", 2026-11-10 (c3-cf-glm-4.7-flash s05); the reset: '
        "cloudflare_meter.py, citing "
        "developers.cloudflare.com/workers-ai/platform/pricing/",
    ),
    ErrorPattern(
        re.compile(r"go usage limit exceeded", re.I),
        "provider",
        "go-reset",
        "Go usage limit exceeded",
        # OpenCode's own quota error for the Go plan (the error event's type
        # is provider.quota), as foreman 25.120 and 25.119b reported it on
        # 2026-10-24 (docs/plan/followups/F67.tsv). The error names no
        # window and carries no reset time: Go's inference responses have no
        # usage headers, even on a 429 (opencode_go.py), so the reset is read
        # from the console's meter when the refusal is classified.
        'opencode error provider.quota: Go usage limit exceeded; foreman '
        "25.120 and 25.119b, 2026-10-24 (docs/plan/followups/F67.tsv); "
        "the windows: opencode_go.py",
    ),
    ErrorPattern(
        re.compile(r"usage limit has been reached", re.I),
        "provider",
        "codex-reset",
        "ChatGPT usage limit reached",
        # OpenCode's quota error for the ChatGPT Plus plan (provider.quota:
        # "The usage limit has been reached"), as foreman runs on
        # openai/gpt-6.1-sol died with it (russ's brief for F201,
        # 2026-10-26; docs/plan/followups/F201.tsv). It names no window
        # and carries no reset, so the reset is read from the Codex usage
        # meter (codex_meter.py) when the refusal is classified.
        'opencode error provider.quota: "The usage limit has been '
        'reached", foreman runs on openai/gpt-6.1-sol (russ, 2026-10-26; '
        "docs/plan/followups/F201.tsv); the windows: codex_meter.py",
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
        re.compile(r"timed out waiting for response headers", re.I),
        "model",
        datetime.timedelta(minutes=30),
        "transport timeout waiting for response headers",
        # Thirty minutes because a transport timeout is transient; a repeat
        # re-marks the model (follow-up F354).
        "opencode error provider.transport observed 2026-11-01 "
        "(foreman-9, foreman-10, followups F354)",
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


class CostDataError(Exception):
    """The dashboard's cost data cannot be used, ready to print."""


Chains = collections.namedtuple("Chains", ["roles", "providers"])
Entry = collections.namedtuple("Entry", ["backend", "model", "effort"])
# `tiers` (one whole number per model, never falling down the chain) and
# `tier_penalty` (pool points a merged step for each tier below the best
# available) are both None for a chain that declares no tiers.
Role = collections.namedtuple(
    "Role", ["models", "non_deciding", "tiers", "tier_penalty"],
    defaults=(None, None))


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
    return default_chains_path(environ)


def default_chains_path(environ):
    """The default chain file of the HOME in `environ`.

    It is the only chain file that may be missing (load_config)."""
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


def dashboard_state_path(flag, environ):
    """The dashboard's state: --dashboard-state, else state.json in
    $DCFS_DASHBOARD_DIR, else in the default directory (as dashboard_lanes)."""
    if flag:
        return flag
    if environ.get("DCFS_DASHBOARD_DIR"):
        return os.path.join(environ["DCFS_DASHBOARD_DIR"], "state.json")
    home = environ.get("HOME", "/")
    return os.path.join(home, ".cache", "dcfs-dashboard", "state.json")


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
    backend with claude's effort E; `api/M[#E]` is foreman's api backend, the
    model `api/M` (the prefix is what puts foreman on the route) with
    claude's effort E; any other provider/model[#variant] is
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
    if provider in (MAX_ROUTE, API_ROUTE):
        if variant and variant not in CLAUDE_EFFORTS:
            raise EntryError(
                f"has effort {variant!r}, want one of "
                + ", ".join(CLAUDE_EFFORTS)
            )
        if provider == API_ROUTE:
            return Entry("api", name, variant or None)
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


def _tiers(path, text, role, table, count):
    """Returns (tiers, tier_penalty) of a role's table, both None if it
    declares neither; a chain that declares one must declare the other."""
    tiers = table.get("tiers")
    penalty = table.get("tier_penalty")
    if tiers is None and penalty is None:
        return None, None
    if tiers is None:
        _fail(path, text, f"[{role}] tier_penalty needs tiers", role,
              _key("tier_penalty"), _key(role))
    if penalty is None:
        _fail(path, text, f"[{role}] tiers needs tier_penalty", role,
              _key("tiers"), _key(role))
    if (isinstance(penalty, bool) or not isinstance(penalty, (int, float))
            or not math.isfinite(penalty) or penalty < 0):
        _fail(path, text, f"[{role}] tier_penalty must be a number, 0 or "
              "more (pool points a merged step for each tier below the "
              "best available)", role, _key("tier_penalty"), _key(role))
    problem = None
    if not isinstance(tiers, list) or any(
            isinstance(tier, bool) or not isinstance(tier, int) or tier < 0
            for tier in tiers):
        problem = "must be a list of whole numbers from 0"
    elif len(tiers) != count:
        problem = f"lists {len(tiers)} tiers for {count} models"
    elif tiers != sorted(tiers):
        problem = ("falls down the chain: a later model cannot be of a "
                   "better tier than an earlier one, since chain order is "
                   "the order of fit")
    if problem:
        _fail(path, text, f"[{role}] tiers {problem}", role, _key("tiers"),
              _key(role))
    return tuple(tiers), penalty


def parse_chains(text, path, data=None):
    """Parses and checks the chain file's text; `path` is for messages."""
    if data is None:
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
            if key not in ROLE_KEYS:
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
        tiers, penalty = _tiers(path, text, name, table, len(models))
        roles[name] = Role(
            models,
            _model_list(path, text, name, table, "non_deciding"),
            tiers,
            penalty,
        )
    return Chains(roles, providers)


def config_seed(name):
    """The path of the checked-in seed `name` in tools/agents/config."""
    return os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        "config", name)


def load_config(seed, overlay, default=None):
    """Loads the required seed and the overlay (merge_config).

    The overlay may be missing only when it is `default`, the path under
    ~/.config/dcfs: a path someone named (--chains, $DCFS_MODEL_CHAINS,
    $DCFS_POOLS) that does not exist is a typo, not the seed.
    """
    with open(seed, "rb") as f:
        data = tomllib.load(f)
    try:
        with open(overlay, "rb") as f:
            local = tomllib.load(f)
    except FileNotFoundError:
        if default is None or os.path.normpath(overlay) != os.path.normpath(
                default):
            raise
        return data
    return merge_config(data, local)


def merge_config(seed, local):
    """Returns local values over seed values, recursively by table key.

    A role's `models`, `tiers`, `tier_penalty` and `non_deciding` go
    together: a local table that sets `models` and not `tiers` drops the
    seed's `tiers`, `tier_penalty` and `non_deciding`, which would no longer
    match.
    """
    result = dict(seed)
    for key, value in local.items():
        if isinstance(value, dict) and isinstance(result.get(key), dict):
            merged = merge_config(result[key], value)
            if "models" in value and "tiers" not in value:
                # Only the seed's keys go: the local table's own stay.
                for dropped in ("tiers", "tier_penalty", "non_deciding"):
                    if dropped not in value:
                        merged.pop(dropped, None)
            value = merged
        result[key] = value
    return result


def load_chains(path, environ=None):
    """The chains of `path` over the seed.

    `environ` (default: the process's) names the HOME whose default chain
    file may be missing."""
    try:
        data = load_config(
            config_seed("model_chains.toml"), path,
            default_chains_path(os.environ if environ is None else environ))
        try:
            with open(path, encoding="utf-8") as f:
                text = f.read()
        except FileNotFoundError:
            path = config_seed("model_chains.toml")
            with open(path, encoding="utf-8") as f:
                text = f.read()
    except (OSError, ValueError) as e:
        raise ChainError(f"cannot read chain file {path}: {e}") from e
    return parse_chains(text, path, data)


def provider_of(model):
    return model.split("/", 1)[0]


def non_deciding_key(provider):
    """The mark that blocks `provider` for every job but a deciding review
    (foreman.py sets it when the provider's reserve refuses a job)."""
    return f"{provider}@non-deciding"


def provider_kind(chains, provider):
    """The kind of `provider`: a route is always a subscription pool, any
    other provider is what `[providers]` says, else paid."""
    if provider in ROUTES:
        return ROUTE_KIND
    return chains.providers.get(provider, "paid")


# The Claude login a job runs under when its CLAUDE_CONFIG_DIR names none.
DEFAULT_LOGIN = "~/.claude"


def other_login(account):
    """The Claude login `account` as one path, or None for the default.

    `account` is a configuration directory (CLAUDE_CONFIG_DIR), or None.
    """
    if not account:
        return None
    path = os.path.normpath(os.path.expanduser(account))
    if path == os.path.normpath(os.path.expanduser(DEFAULT_LOGIN)):
        return None
    return path


class Availability:
    """The marks: {key: {"until": ISO time or None, "reason": str}}.

    A mark of the `max` route is its Claude login's alone (F1409): the two
    subscriptions have two weeks, and one's limit says nothing of the
    other's. `account` is the login the caller runs under (other_login);
    its marks of `max` are kept under keyed(), and every other mark is
    every login's.
    """

    def __init__(self, path, account=None):
        self.path = path
        self.login = other_login(account)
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

    def keyed(self, key):
        """The key the mark `key` is kept under for this login."""
        if self.login is None or provider_of(key).split("@")[0] != MAX_ROUTE:
            return key
        return f"{key}@login:{self.login}"

    def mark(self, key, until, reason):
        self.marks[self.keyed(key)] = {
            "until": None if until is None else format_time(until),
            "reason": reason,
        }
        self.save()

    def blocking(self, model, now, deciding=True):
        """Returns (key, mark) of a live mark covering `model`, or None.

        A mark on the provider, on `provider/model` (every variant) or on
        the full `provider/model#variant` covers it. A mark is live until its
        time; an expired one is only compared with the clock, never removed
        by a timer. A job that is not a deciding review (`deciding` False)
        is covered by the provider's non-deciding mark too.
        """
        keys = [provider_of(model), model.split("#", 1)[0], model]
        if not deciding:
            keys.append(non_deciding_key(provider_of(model)))
        for key in map(self.keyed, keys):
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


def go_window_reset(read, now):
    """The reset time the Go quota refusal marks, from the meter.

    The five-hour window's reset when that window is used up, else the
    week's: the refusal names no window, so the shortest window is asked
    first and the week stands for the rest. A meter that cannot be read
    (or is not given) leaves the reset unknown, so GO_FALLBACK stands in.
    A meter that shows no window used up means the refusal is stale; the
    week's reset is marked anyway, and `clear` lifts the mark once the
    meter shows room again.
    """
    if read is None:
        return now + GO_FALLBACK
    try:
        status = read()
    except Exception:
        # The reader is the one pick's Go gate also uses, and it may break
        # in ways GoMeterError does not name; the mark must not fail with
        # it (GoGate.blocking catches just as widely).
        return now + GO_FALLBACK
    five = status.windows["fiveHour"]
    if five.used_up:
        return five.resets
    return status.windows["week"].resets


def codex_window_reset(read, now):
    """The reset time the Plus quota refusal marks, from the meter.

    The later reset of the windows that are used up (codex_meter.limit_reset,
    the reset `codex_meter.py --reset` prints). A meter that cannot be read
    (or is not given) leaves it unknown, so CODEX_FALLBACK stands in; one
    that shows no window used up means the refusal is stale, and the week's
    reset is marked anyway, as go_window_reset does.
    """
    if read is None:
        return now + CODEX_FALLBACK
    try:
        status = read()
    except Exception:
        # As in go_window_reset: the mark must not fail with the reader, and
        # nothing of the exception, which may quote the credential, is kept.
        return now + CODEX_FALLBACK
    return (plus_meter.limit_reset(status)
            or status.windows[plus_meter.WINDOWS[-1]].resets)


def cloudflare_reset(read, now):
    """The time the Workers AI daily-limit refusal marks, from the meter.

    The meter's reset when the day's neurons are used up. A meter that
    shows room means the refusal is stale: on 2026-11-11 Workers AI refused
    at 00:02Z and 03:09Z while the meter read 0 neurons of the day (Main
    msg 667). It returns now then, which cmd_from_error takes as nothing to
    mark; foreman reads the meter before every Workers AI job
    (foreman.cloudflare_refusal), and that newer reading decides. Unlike
    go_window_reset and codex_window_reset, which mark a stale refusal to
    the week's reset for `clear` to lift, this does not mark to the day's
    reset: nothing clears a Workers AI mark when the meter shows room, and
    a stale refusal would idle the pool for the rest of the day (Main msg
    667). A refusal that goes on is held by screen_driver (limit_reset). A
    meter that cannot be read (or is not given) leaves the next UTC
    midnight, the documented reset.
    """
    if read is None:
        return next_utc_midnight(now)
    try:
        status = read()
    except Exception:
        # As in go_window_reset: the mark must not fail with the reader.
        return next_utc_midnight(now)
    if status.percent < 100:
        return now
    return parse_time(status.resets)


# agy's spent-quota line: "error: Individual quota reached. ... Resets in
# 4h45m45s." The wait is the reset_time of the pool's five-hour bucket in
# `agy -p /usage` (docs/plan/notes/agy-quota-2026-11-01.md), so the mark
# runs to it, not to a guess; a week is the longest wait taken, and a
# number of more than nine significant digits counts as the week, so that
# no wait overflows a timedelta or int().
AGY_QUOTA_LINE = re.compile(r"Individual quota reached", re.I)
AGY_RESET_IN = re.compile(
    r"Resets in (?P<wait>(?:(?P<h>\d+)h)?(?:(?P<m>\d+)m)?(?:(?P<s>\d+)s)?)",
    re.I)
MAX_AGY_WAIT_S = 7 * 24 * 3600


def _agy_seconds(digits, unit_s):
    """Returns digits (a string or None) as seconds, at most a week."""
    if not digits:
        return 0
    if len(digits.lstrip("0")) > 9:
        return MAX_AGY_WAIT_S
    return min(int(digits) * unit_s, MAX_AGY_WAIT_S)


def agy_quota_class(text, now):
    """Returns the ErrorClass of agy's spent-quota line, else None."""
    if not AGY_QUOTA_LINE.search(text):
        return None
    found = AGY_RESET_IN.search(text)
    seconds = 0
    if found:
        seconds = (_agy_seconds(found["h"], 3600)
                   + _agy_seconds(found["m"], 60)
                   + _agy_seconds(found["s"], 1))
    reason = "agy quota reached"
    if seconds <= 0:
        return ErrorClass("model", now + HOUR, reason)
    return ErrorClass(
        "model",
        now + datetime.timedelta(seconds=min(seconds, MAX_AGY_WAIT_S)),
        f"{reason}, resets in {found['wait']}")


def classify_error(text, now, retry_after_ms=None, go_meter=None,
                   codex_meter_read=None, cloudflare_read=None):
    """Returns an ErrorClass for an availability error message, else None.

    `retry_after_ms` is OpenCode's retryAfterMs, if the error had one. A row
    that uses it marks until now plus that wait, capped; a zero or negative
    wait is not a reset time, so the row's own time stands. `go_meter` is
    the Go meter reader (main's); the Go row reads it for the reset of the
    window the refusal used up (go_window_reset); `codex_meter_read` is the
    Plus reader, which the "codex-reset" row reads the same way, and
    `cloudflare_read` the Workers AI reader, for "cloudflare-reset"
    (cloudflare_reset).
    """
    agy = agy_quota_class(text, now)
    if agy:
        return agy
    for pattern in ERROR_PATTERNS:
        if pattern.regex.search(text):
            if pattern.until == "midnight":
                until = next_utc_midnight(now)
            elif pattern.until == "cleared":
                until = None
            elif pattern.until == "go-reset":
                until = go_window_reset(go_meter, now)
            elif pattern.until == "codex-reset":
                until = codex_window_reset(codex_meter_read, now)
            elif pattern.until == "cloudflare-reset":
                until = cloudflare_reset(cloudflare_read, now)
            elif pattern.uses_retry_after and (retry_after_ms or 0) > 0:
                wait_ms = min(retry_after_ms, MAX_RETRY_AFTER_MS)
                until = now + datetime.timedelta(milliseconds=wait_ms)
            else:
                until = now + pattern.until
            return ErrorClass(pattern.scope, until, pattern.reason)
    return None


class MeterGate:
    """Skips an entry of one provider whose plan window is used up.

    The meter varies, so it is read when the first entry of the provider in a
    pick is reached, and only then: a pick that never reaches one does not
    touch the network. A meter that cannot be read says why once and blocks
    nothing, which is how `pick` behaved before the meter was read. A window
    used up gates the entry as it would any other: nothing public says the
    account's balance (Extra Usage) pays past it.
    """

    provider = ""
    meter_name = ""

    def __init__(self, read, err):
        self.read = read
        self.err = err
        self.status = None
        self.asked = False

    def fail(self, why):
        self.err.write(
            f"pick: cannot read the {self.meter_name} meter, not checking "
            f"its windows: {why}\n"
        )

    def used_up_windows(self):
        """[(label, reset)] of the windows of self.status that are used up."""
        raise NotImplementedError

    def blocking(self, model):
        """Why `model` cannot be used now, or None."""
        if provider_of(model) != self.provider:
            return None
        if not self.asked:
            self.asked = True
            try:
                self.status = self.read()
            except Exception as e:
                # The one boundary where pick must not fall over: a reader
                # that breaks in a way its own error type does not name still
                # lets pick go by the marks. Only the type is said for those,
                # since the text of an exception from the standard library
                # may quote the credential (http.client does).
                self.fail(
                    str(e) if isinstance(e, self.meter_error)
                    else type(e).__name__)
        if self.status is None:
            return None
        used_up = [
            f"{self.provider} {label} window used up, resets "
            f"{format_time(reset)}"
            for label, reset in self.used_up_windows()
        ]
        return "; ".join(used_up) or None


class GoGate(MeterGate):
    """The OpenCode Go plan's windows (opencode_go.py)."""

    provider = GO_PROVIDER
    meter_name = "Go"
    meter_error = opencode_go.GoMeterError

    def used_up_windows(self):
        return [(opencode_go.WINDOW_LABELS[w.name], w.resets)
                for w in self.status.windows.values() if w.used_up]


class CodexGate(MeterGate):
    """The ChatGPT Plus plan's windows (codex_meter.py)."""

    provider = CODEX_PROVIDER
    meter_name = "ChatGPT Plus"
    meter_error = plus_meter.CodexMeterError

    def used_up_windows(self):
        return [(w.label, w.resets)
                for w in self.status.windows.values() if w.used_up]


def read_cost_facts(path, role):
    """Returns ({entry: facts}, time of the plan) for `role`, from the
    dashboard's state file; raises CostDataError if it cannot say.

    The plan section of state.json holds, for each role, the facts of every
    entry of its chain (cost_data.entry_facts). A section whose collector
    failed at the last refresh is the one before it, named in `stale`, and is
    not used.
    """
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
    except FileNotFoundError as e:
        raise CostDataError(
            f"{path} does not exist; `dashboard.py refresh` writes it"
        ) from e
    except (OSError, ValueError) as e:
        raise CostDataError(f"cannot read {path}: {e}") from e
    plan = data.get("plan") if isinstance(data, dict) else None
    if not isinstance(plan, dict) or not isinstance(plan.get("facts"), dict):
        raise CostDataError(f"{path} has no plan section with facts")
    stale = data.get("stale")
    if isinstance(stale, list) and "plan" in stale:
        raise CostDataError(
            f"the plan section of {path} is stale: its collector failed at "
            "the last refresh"
        )
    facts = plan["facts"].get(role)
    if not isinstance(facts, dict):
        raise CostDataError(f"{path} has no facts for role {role}")
    when = plan.get("now")
    return facts, when if isinstance(when, str) else "an unknown time"


def explain_lines(role_name, role, choice, excluded, source):
    """Returns the lines `pick --explain` prints after the entry.

    They give the figures of every entry of the chain that was a
    candidate, in order, and why the winner won.
    """
    if role.tiers is None:
        head = "no tiers declared"
    else:
        head = f"tier penalty {role.tier_penalty:.2f} pp a tier below the best"
    lines = [f"explanation for {role_name} ({head}; cost data: {source}):"]
    rows = {row["entry"]: row for row in choice.rows}
    for model in role.models:
        if model in excluded:
            lines.append(f"  {model}: excluded ({excluded[model]})")
        elif model in rows:
            # An entry --only left out is in neither.
            lines.append("  " + pick_cost.row_text(rows[model]))
    lines.append(f"  chosen {choice.entry}: {choice.why}")
    return lines


def default_codex_reader(environ):
    """The reader of the ChatGPT Plus meter, with the credential under $HOME."""
    return lambda: plus_meter.read_status(
        plus_meter.db_path(environ.get("HOME", "/"))
    )


def default_cloudflare_reader(environ, now):
    """The reader of the Workers AI meter, with the config under $HOME."""
    config = os.path.join(environ.get("HOME", "/"),
                          neuron_meter.CONFIG.removeprefix("~/"))
    return lambda: neuron_meter.read_status(config, now)


def pools_path(environ, home):
    """pools.toml: $DCFS_POOLS, else ~/.config/dcfs/pools.toml under
    `home`."""
    return environ.get("DCFS_POOLS") or os.path.join(
        home, ".config", "dcfs", "pools.toml")


def default_admission_view(environ, now, proc_root="/proc"):
    """A function: admission's view now of the entries it is given.

    Each entry's admission.pick_view, {entry: view}, from admission's own
    files under `environ`'s HOME (the pools file $DCFS_POOLS if set), with
    the foreman jobs running in `proc_root` that an open reservation of the
    ledger started (admission.reserved_running, F1260): one not yet
    admitted, or deferring, fills no pool. An entry of the API route is
    refused as the route would refuse its launch at `now`, by the credit
    ledger and the key file under the same HOME (api_route.refusal).
    Raises ChainError when they cannot be read, which is no answer."""
    def view(entries):
        # admission imports this module, so it is imported when asked; a
        # Bazel target must list it (the model_chain binary does).
        try:
            import admission
        except ImportError as e:
            raise ChainError(f"admission is not in this build ({e})") from e
        home = environ.get("HOME")
        if not home:
            raise ChainError("no HOME, so admission's files cannot be found")
        cache = os.path.join(home, ".cache")
        ledger = os.path.join(cache, "dcfs", "admission_reservations.json")
        try:
            pools = admission.read_pools(pools_path(environ, home))
            history = admission.read_history(os.path.join(
                cache, "dcfs-dashboard", "pools_history.json"))
            body = admission.admission_reservations.read_body(ledger)
            running = admission.reserved_running(
                body["reservations"], proc_root, {os.getpid()})
            api_refusal = functools.partial(
                api_route.refusal,
                ledger=os.path.join(
                    home, api_credit.LEDGER.removeprefix("~/")),
                key_file=os.path.join(
                    home, api_route.KEY_FILE.removeprefix("~/")),
                now=lambda: now)
            # pick_view reads no cost measurements.
            return {e: admission.pick_view(e, pools, history, body, None,
                                           running, now,
                                           api_refusal=api_refusal)
                    for e in entries}
        except (admission.InputError, OSError, ValueError, KeyError,
                TypeError, AttributeError) as e:
            raise ChainError(
                f"{type(e).__name__}: {e}"
                + (f" ({e.__cause__})" if e.__cause__ else "")) from e
    return view


def meter_blocking(gates, model):
    """Why a plan meter blocks `model`, or None."""
    return next((w for w in (g.blocking(model) for g in gates) if w), None)


def cmd_pick(args, chains, avail, now, out, err, gates, cost_path,
             admission_view=None):
    """Prints the entry `args.role` should run now.

    Its non-deciding entries follow. With `args.only`, the chain is those
    of its entries, in its order. A role with tiers is ranked by
    pick_cost: by loss, with an entry admission refuses now
    (`admission_view`, a function of the available entries: {entry:
    admission.pick_view}) ranked last.
    """
    if args.role not in ROLES:
        err.write(f"unknown role {args.role!r}; roles are {', '.join(ROLES)}\n")
        return EXIT_ERROR
    role = chains.roles.get(args.role)
    if role is None:
        err.write(f"the chain file has no chain for role {args.role}\n")
        return EXIT_ERROR
    # Only a role with tiers is weighed by cost, and only --explain wants the
    # figures of a role without: any other pick stops at its first available
    # entry, as it always did, and so reads neither the cost data nor, past
    # that entry, the Go meter.
    weighed = role.tiers is not None or args.explain
    excluded = {}
    available = []
    deciding = args.role in DECIDING_ROLES
    stray = [entry for entry in args.only if entry not in role.models]
    if stray:
        err.write(f"pick: --only {stray[0]} is no entry of the chain of "
                  f"{args.role}\n")
        return EXIT_ERROR
    for model in role.models:
        if args.only and model not in args.only:
            continue
        blocked = avail.blocking(model, now, deciding)
        if blocked is not None:
            why = describe_mark(*blocked)
        else:
            why = meter_blocking(gates, model)
        if why is not None:
            excluded[model] = why
            continue
        available.append(model)
        if not weighed:
            break
    if not available:
        err.write(
            f"role {args.role}: every model in its chain is exhausted; stop "
            "and report, do not substitute a weaker model\n  "
            + "\n  ".join(f"{m} ({why})" for m, why in excluded.items())
            + "\n"
        )
        return EXIT_EXHAUSTED
    facts, source = {}, "none"
    if weighed:
        try:
            facts, when = read_cost_facts(cost_path, args.role)
            source = f"the dashboard plan of {when}"
        except CostDataError as e:
            err.write(f"pick: no cost data ({e}); every entry's loss is "
                      "unknown\n")
    views = {}
    if role.tiers is not None and admission_view is not None:
        try:
            views = admission_view(available)
        except ChainError as e:
            err.write(f"pick: admission gave no answer ({e}); no entry is "
                      "ranked last for a refusal\n")
    tiers = dict(zip(role.models, role.tiers or ()))
    choice = pick_cost.choose(
        [
            pick_cost.Candidate(m, tiers.get(m), facts.get(m), views.get(m))
            for m in available
        ],
        role.tier_penalty,
    )
    if excluded:
        err.write(
            "pick: skipped "
            + "; ".join(f"{m} ({why})" for m, why in excluded.items())
            + "\n"
        )
    last = [r for r in choice.rows
            if r["refused"] is not None and r["entry"] != choice.entry]
    if last:
        err.write(
            "pick: ranked last: "
            + "; ".join(f"{r['entry']} (admission refuses it now: "
                        f"{r['refused']})" for r in last)
            + "\n"
        )
    down = pick_cost.stepped_down(choice)
    if down:
        err.write(f"pick: {down}\n")
    out.write(choice.entry + "\n")
    for extra in role.non_deciding:
        if (avail.blocking(extra, now, deciding=False) is None
                and meter_blocking(gates, extra) is None):
            out.write(f"non-deciding {extra}\n")
    if args.explain:
        out.write(
            "\n".join(explain_lines(args.role, role, choice, excluded, source))
            + "\n"
        )
    return EXIT_OK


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
            blocked = avail.blocking(
                model, now, deciding=name in DECIDING_ROLES and not label
            )
            state = "available"
            if blocked is not None:
                state = "exhausted " + describe_mark(*blocked)
            out.write(f"  {number}. {label}{model} [{kind}] {state}\n")
    return EXIT_OK


def cmd_exhausted(args, avail, now, out, err):
    if args.non_deciding_only and not PROVIDER_NAME.match(args.target):
        err.write(
            f"--non-deciding-only takes a provider, not {args.target!r}\n"
        )
        return EXIT_ERROR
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
    key = args.target
    if args.non_deciding_only:
        key = non_deciding_key(args.target)
    avail.mark(key, until, args.reason)
    kept = avail.keyed(key)
    out.write(f"marked {describe_mark(kept, avail.marks[kept])}\n")
    return EXIT_OK


def cmd_clear(args, avail, out):
    if avail.keyed(args.target) in avail.marks:
        del avail.marks[avail.keyed(args.target)]
        avail.save()
        out.write(f"cleared {args.target}\n")
    else:
        out.write(f"{args.target} was not marked\n")
    return EXIT_OK


def foreman_flags(entry):
    """The foreman flags `--backend`, `--model` and, if any, `--effort`."""
    flags = f"--backend {entry.backend}\n--model {entry.model}\n"
    if entry.effort:
        flags += f"--effort {entry.effort}\n"
    return flags


def cmd_foreman_args(args, out, err, review_pick=None):
    """Prints the flags for a worker entry; with --role ROLE also `--role
    ROLE`, so foreman runs the pick of that chain and refuses a --model
    that isn't the pick (F1029, F1227); with --review ROLE also the
    review flags of the reviewer `review_pick(role, out)` picks.

    foreman refuses an agy review of a claude or opencode worker with no
    --review-model, so a dispatch driven by the chain names the review too.
    foreman has no review effort flag, so the reviewer's variant of a `max`
    entry is dropped; an `api/` entry is foreman's API review route, whose
    --review-model keeps its #EFFORT.
    """
    try:
        entry = parse_entry(args.entry)
    except EntryError as e:
        err.write(f"foreman-args: {args.entry!r} {e}\n")
        return EXIT_ERROR
    if args.role is not None and args.role not in ROLES:
        # "" is a named role too: printing no --role line for it would
        # launch foreman as if no role had been said.
        err.write(f"foreman-args: unknown role {args.role!r}; roles are "
                  f"{', '.join(ROLES)}\n")
        return EXIT_ERROR
    review = ""
    if args.review is not None:
        picked = io.StringIO()
        code = review_pick(args.review, picked)
        if code != EXIT_OK:
            return code
        reviewer = parse_entry(picked.getvalue().splitlines()[0])
        review_model = reviewer.model
        if reviewer.backend == API_ROUTE and reviewer.effort:
            review_model += f"#{reviewer.effort}"
        review = (f"--review-backend {reviewer.backend}\n"
                  f"--review-model {review_model}\n")
    role = f"--role {args.role}\n" if args.role is not None else ""
    out.write(foreman_flags(entry) + role + review)
    return EXIT_OK


def cmd_from_error(
    args, chains, avail, now, out, go_meter, codex_meter_read,
    cloudflare_read
):
    found = classify_error(
        args.text, now, args.retry_after_ms, go_meter, codex_meter_read,
        cloudflare_read)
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
    if found.until is not None and found.until <= now:
        # A refusal its meter contradicts (cloudflare_reset): a mark ending
        # now would only replace a mark that stands.
        out.write("not marked: the meter shows room, so the refusal is "
                  f"stale: {found.reason}\n")
        return EXIT_NOTHING_MARKED
    target = args.model if found.scope == "model" else provider
    avail.mark(target, found.until, found.reason)
    out.write(f"exhausted {target} {until}: {found.reason}\n")
    return EXIT_OK


# The catalogue sources: each is a command whose stdout lists model
# ids, run read-only through one runner so a test never runs them.
# `opencode models` prints one `provider/model` per line for every provider
# opencode has connected (observed output: F842 quotes `yubaba/qwen3.8-27b`
# as one of its lines). `agy models` (read from `agy help`: "models  List
# available models") prints `ID<TAB>Display name` after a "Fetching available
# models..." line; the route `agy` is the provider. The claude CLI has no
# model listing, so Claude's models are the chains file's `max/` entries and
# the aliases foreman accepts, and no paid API is called.
OPENCODE_MODELS = ("opencode", "models")
AGY_MODELS = ("agy", "models")
CLAUDE_ALIASES = ("haiku", "sonnet", "opus")
# Of OpenRouter the check lists the `:free` ids only: that scope is the
# F1009 row's ("OpenRouter :free", docs/plan/followups/F1009.tsv).
OPENROUTER = "openrouter"
FREE_SUFFIX = ":free"
# Speed tiers of one model; `#effort` is the entry's variant.
SPEED_SUFFIXES = ("-ultrafast", "-flex", "-fast")
# agy puts the effort in the id (agy/gemini-4-argon-medium).
AGY_EFFORT = re.compile(r"-(?:low|medium|high)$")
EXCLUSIONS_NAME = "dcfs-model-catalogue-exclusions.tsv"
DEFAULT_RUNS = os.path.join(".cache", "dcfs", "foreman-13", "runs")
# A `provider/model` in a score table cell: the provider starts with a
# letter that no word character, slash, dot, @ or hyphen precedes, so a
# score such as 4/5 never matches.
TABLE_ID = re.compile(
    r"(?<![\w/.@-])[A-Za-z][A-Za-z0-9_.-]*/[A-Za-z0-9@][^\s|`,;()]*")
RUN_LOG_ID = re.compile(
    r"identity: (\S+)|--(?:entry|model)[ =](\S+)|\bhold (\S+) until")


def run_command(argv):
    """The default catalogue runner: (exit code, stdout) of `argv`; 127 when
    the program is missing."""
    try:
        done = subprocess.run(
            list(argv), stdin=subprocess.DEVNULL, capture_output=True,
            text=True, errors="replace", check=False)
    except OSError:
        return 127, ""
    return done.returncode, done.stdout


def canonical(model):
    """`model` without its `#effort`, one speed suffix and, on the `agy`
    route, the effort in the id: the same model."""
    model = model.split("#", 1)[0]
    if provider_of(model) == AGY_ROUTE:
        model = AGY_EFFORT.sub("", model)
    for suffix in SPEED_SUFFIXES:
        if model.endswith(suffix):
            return model[:-len(suffix)]
    return model


def known_forms(model):
    """The spellings a screen of `model` covers: with the provider prefix
    and without it (a model screened on another route is the same model)."""
    model = canonical(model)
    forms = {model}
    if "/" in model:
        forms.add(model.split("/", 1)[1])
    return forms


def catalogue_entries(runner, claude_in_use):
    """([(provider, model)], [unreadable sources]) of every source. The
    Claude aliases count only when the chains file uses the `max` route:
    the claude CLI cannot say whether it is connected."""
    found, unreadable = set(), []
    code, text = runner(OPENCODE_MODELS)
    if code != 0:
        unreadable.append(f"{' '.join(OPENCODE_MODELS)} (exit {code})")
    else:
        for line in text.splitlines():
            provider, _, model = line.strip().partition("/")
            if not provider or not model or " " in line.strip():
                continue
            if provider == OPENROUTER and not model.endswith(FREE_SUFFIX):
                continue
            found.add((provider, model))
    code, text = runner(AGY_MODELS)
    if code != 0:
        unreadable.append(f"{' '.join(AGY_MODELS)} (exit {code})")
    else:
        # Only the lines with a tab are models; the banner has none.
        for line in text.splitlines():
            model = line.split("\t", 1)[0].strip()
            if "\t" in line and model:
                found.add((AGY_ROUTE, model))
    if claude_in_use:
        found.update((MAX_ROUTE, alias) for alias in CLAUDE_ALIASES)
    return sorted(found), unreadable


def screen_record_models(runs, notes):
    """The model ids that run.log files under `runs` (identity lines and
    entry arguments) and score tables in `notes` name. A missing directory
    names none."""
    names = []
    for root, _, files in os.walk(runs):
        if "run.log" in files:
            with open(os.path.join(root, "run.log"), encoding="utf-8",
                      errors="replace") as f:
                for line in f:
                    for match in RUN_LOG_ID.finditer(line):
                        names.append(next(g for g in match.groups() if g))
    tables = (glob.glob(os.path.join(notes, "model-trial-*", "*.md"))
              + glob.glob(os.path.join(notes, "*screen*.md")))
    for path in tables:
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                if line.lstrip().startswith("|"):
                    names.extend(TABLE_ID.findall(line))
    return names


def read_exclusions(paths, required=False):
    """{provider/model: reason} of the TSV files (`#` lines are comments).
    A file that is not there is no exclusions, unless `required`, which
    raises the FileNotFoundError; one that is not UTF-8 is a ChainError
    naming it."""
    excluded = {}
    for path in paths:
        try:
            with open(path, encoding="utf-8") as f:
                lines = f.read().splitlines()
        except FileNotFoundError:
            if required:
                raise
            continue
        except ValueError as e:
            raise ChainError(f"cannot read {path}: {e}") from e
        for number, line in enumerate(lines, 1):
            if not line.strip() or line.startswith("#"):
                continue
            model, tab, reason = line.partition("\t")
            if not tab or not reason.strip():
                raise ChainError(
                    f"{path}:{number}: want MODEL<TAB>REASON, got {line!r}")
            excluded[model.strip()] = reason.strip()
    return excluded


def read_pools(environ, err):
    """The pools of pools.toml (admission.read_pools), [] with a note on
    `err` when they cannot be read: the pool column then says what the
    chains file does."""
    # admission imports this module, so it is imported when asked; read_pools
    # turns an unreadable or malformed file into an InputError.
    import admission
    home = environ.get("HOME", "/")
    try:
        return admission.read_pools(pools_path(environ, home))
    except admission.InputError as e:
        err.write(f"pools unreadable: {e}\n")
        return []


def pool_names(chains, pools, provider, model):
    """The pools that draw `provider/model` (admission.pools_of), else the
    kind the chains file gives the provider (a route is a subscription),
    else "unknown"."""
    if pools:
        import admission  # imported when asked, as in read_pools
        names = sorted(pool["name"] for pool in admission.pools_of(
            f"{provider}/{model}", pools) if "name" in pool)
        if names:
            return " + ".join(names)
    if provider in ROUTES or provider in chains.providers:
        return provider_kind(chains, provider)
    return "unknown"


def cmd_catalogue(args, chains, chains_file, environ, out, err, runner):
    home = environ.get("HOME", "/")
    runs = args.runs or os.path.join(home, DEFAULT_RUNS)
    notes = args.notes or os.path.join(
        environ.get("BUILD_WORKSPACE_DIRECTORY") or os.getcwd(),
        "docs", "plan", "notes")
    seed = config_seed(EXCLUSIONS_NAME)
    beside = os.path.join(os.path.dirname(os.path.abspath(chains_file)),
                          EXCLUSIONS_NAME)
    try:
        excluded = read_exclusions([seed])
        excluded.update(read_exclusions(
            [args.exclusions or beside], required=bool(args.exclusions)))
        names = [m for role in chains.roles.values()
                 for m in role.models + role.non_deciding]
        claude_in_use = any(provider_of(n) == MAX_ROUTE for n in names)
        names += screen_record_models(runs, notes)
    except (OSError, ValueError) as e:
        raise ChainError(f"cannot read: {e}") from e
    known = set()
    for name in names:
        known |= known_forms(name)
    known_bare = [n.split("/", 1)[-1] for n in known]
    entries, unreadable = catalogue_entries(runner, claude_in_use)
    unscreened, shown = [], []
    for provider, model in entries:
        full = f"{provider}/{model}"
        if known & known_forms(full) or (
                provider == MAX_ROUTE and any(
                    n.startswith("claude-") and model in n.split("-")
                    for n in known_bare)):
            continue
        if full in excluded:
            shown.append((full, excluded[full]))
        else:
            unscreened.append((provider, model))
    for source in unreadable:
        out.write(f"unreadable: {source}\n")
    pools = read_pools(environ, err) if unscreened else []
    for provider, model in unscreened:
        out.write(f"{provider}\t{model}\t"
                  f"{pool_names(chains, pools, provider, model)}\n")
    out.write(f"unscreened: {len(unscreened)}\n")
    if args.show_excluded:
        for full, reason in shown:
            out.write(f"excluded\t{full}\t{reason}\n")
    return EXIT_OK


def build_parser():
    parser = argparse.ArgumentParser(description="Model chains for dcfs roles")
    parser.add_argument("--chains", help="chain file (default: see README)")
    parser.add_argument("--state", help="availability state file")
    parser.add_argument(
        "--dashboard-state",
        help="the dashboard's state.json, whose plan holds the cost figures "
        "pick weighs (default: in $DCFS_DASHBOARD_DIR)",
    )
    sub = parser.add_subparsers(dest="command", required=True)
    pick = sub.add_parser(
        "pick", help="print the available model of least loss"
    )
    pick.add_argument("role")
    pick.add_argument(
        "--explain",
        action="store_true",
        help="after the model, print each candidate's price, cost per merge, "
        "penalty and total, and why the winner won",
    )
    pick.add_argument(
        "--only",
        action="append",
        default=[],
        metavar="ENTRY",
        help="pick among these entries of the chain and no other; "
        "repeatable",
    )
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
    exhausted.add_argument(
        "--non-deciding-only",
        action="store_true",
        help="mark the provider for every job but a deciding review: the "
        "roles dcfs-reviewer, dcfs-style-reviewer and dcfs-rules-reviewer "
        "keep it (its key is PROVIDER@non-deciding)",
    )
    clear = sub.add_parser("clear", help="unmark a provider or model")
    clear.add_argument("target")
    sub.add_parser("show", help="print every chain with availability")
    foreman_args = sub.add_parser(
        "foreman-args", help="print the foreman flags for a chain entry"
    )
    foreman_args.add_argument("entry", help="PROVIDER/MODEL[#VARIANT]")
    foreman_args.add_argument(
        "--role",
        metavar="ROLE",
        help="also print --role ROLE, so foreman runs the pick of that "
        "chain and refuses a --model that isn't the pick",
    )
    foreman_args.add_argument(
        "--review",
        metavar="ROLE",
        help="also print --review-backend and --review-model of the "
        "reviewer `pick ROLE` chooses",
    )
    catalogue = sub.add_parser(
        "catalogue",
        help="list the models a provider offers that no chain or screen "
        "record names",
    )
    catalogue.add_argument(
        "--runs",
        help="a foreman runs directory whose run.log files are screen "
        "records (default: ~/.cache/dcfs/foreman-13/runs)")
    catalogue.add_argument(
        "--notes",
        help="the notes directory whose score tables are screen records "
        "(default: docs/plan/notes of the workspace)")
    catalogue.add_argument(
        "--exclusions",
        help=f"the exclusion TSV (default: {EXCLUSIONS_NAME} beside the "
        "chains file, after the checked-in seed)")
    catalogue.add_argument(
        "--show-excluded", action="store_true",
        help="also print the listed models that are on the exclusion list, "
        "with their reasons")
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
    argv, stdout=None, stderr=None, clock=None, environ=None, go_meter=None,
    codex_meter=None, cloudflare_meter=None, admission_view=None,
    catalogue_runner=None
):
    """Runs the tool; returns the exit code.

    `go_meter` returns an opencode_go.GoStatus or raises GoMeterError; by
    default it reads the console, with the credential under $HOME.
    `codex_meter` is the same for the ChatGPT Plus windows: it returns a
    codex_meter.CodexStatus or raises CodexMeterError. `cloudflare_meter`
    returns a cloudflare_meter.Status or raises CloudflareMeterError; by
    default it reads the Workers AI meter with the config under $HOME.
    `admission_view` is the admission view cmd_pick asks; by default
    default_admission_view. `catalogue_runner` runs the catalogue's source
    commands, argv to (exit code, stdout); by default run_command.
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
    codex_read = codex_meter or default_codex_reader(environ)
    cloudflare_read = cloudflare_meter or default_cloudflare_reader(
        environ, now)
    # foreman-args maps one entry and reads neither file, so a broken state
    # or chain file cannot stop a dispatch, unless --review asks for a pick.
    if args.command == "foreman-args" and args.review is None:
        return cmd_foreman_args(args, out, err)
    try:
        if args.command == "catalogue":
            # It reads no state file, so a corrupt one cannot stop it.
            chains_file = chains_path(args.chains, environ)
            return cmd_catalogue(
                args, load_chains(chains_file, environ), chains_file,
                environ, out, err, catalogue_runner or run_command)
        avail = Availability(state_path(args.state, environ),
                             environ.get("CLAUDE_CONFIG_DIR"))
        if args.command == "clear":
            return cmd_clear(args, avail, out)
        if args.command == "exhausted":
            return cmd_exhausted(args, avail, now, out, err)
        chains_file = chains_path(args.chains, environ)
        chains = load_chains(chains_file, environ)
        gates = (GoGate(go_meter, err), CodexGate(codex_read, err))
        cost_path = dashboard_state_path(args.dashboard_state, environ)
        view = admission_view or default_admission_view(environ, now)
        if args.command == "pick":
            return cmd_pick(
                args, chains, avail, now, out, err, gates, cost_path, view)
        if args.command == "foreman-args":
            return cmd_foreman_args(
                args, out, err,
                lambda role, picked: cmd_pick(
                    argparse.Namespace(role=role, explain=False, only=[]),
                    chains, avail, now, picked, err, gates, cost_path,
                    view))
        if args.command == "show":
            return cmd_show(chains, avail, now, out)
        return cmd_from_error(
            args, chains, avail, now, out, go_meter, codex_read,
            cloudflare_read
        )
    except ChainError as e:
        err.write(f"{e}\n")
        return EXIT_ERROR


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
