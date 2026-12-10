# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""foreman's `api/MODEL` route: the Claude CLI on the Anthropic API through
the local spend-capped forwarder, api_proxy.py (plan step F633, slice M2 of
the model-routes effort).

`--model api/MODEL[#EFFORT]` runs the claude backend on MODEL, a model that
api_prices.py prices, at the CLI's effort EFFORT (the form of a chain entry,
as max/MODEL#EFFORT; F1152). It differs from a subscription run in three
ways, all here: the CLI's environment names the forwarder, so its requests
are priced and charged to the credit ledger (api_credit.py); the forwarder
lives for the run (start, stop); and the run's cost is what the ledger says
the run spent.

The forwarder's token is spendable by any local user who has it, so it is in
neither argv nor an environment variable: a sandbox passes a variable by
copying its value into bubblewrap's argv (lane_sandbox.cc), which any local
user reads from /proc. The CLI gets it from an apiKeyHelper command that
prints it from a file only the run's user reads (settings()). This module
never reads the API key: api_proxy reads it per request, and refusal() only
checks that the file exists. The route is reached by this prefix alone and is
on no model_chain default chain.
"""

import datetime
import json
import os
import shlex
import sys

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import api_audit  # noqa: E402
import api_credit  # noqa: E402
import api_prices  # noqa: E402
import api_proxy  # noqa: E402
import console_balance  # noqa: E402

API_PREFIX = "api/"
KEY_FILE = "~/.config/dcfs/anthropic.key"
# What the run's tokens.json names as the source of its cost.
SOURCE = "Anthropic API credit ledger (api_proxy)"
# The CLI's background calls go to its Haiku model, and the forwarder prices
# only the models in api_prices.PRICES (https://code.claude.com/docs/en/
# env-vars, ANTHROPIC_DEFAULT_HAIKU_MODEL, read 2026-11-07); api_prices.py
# names the model.
HAIKU = api_prices.HAIKU
LOOPBACK_URL = "http://127.0.0.1:"
TOKEN_FILE = "api_token"
# The variables env() sets, for a sandbox to pass in by name.
NAMES = ("ANTHROPIC_BASE_URL", "ANTHROPIC_DEFAULT_HAIKU_MODEL",
         "CLAUDE_CODE_DISABLE_EXPERIMENTAL_BETAS")
# What the CLI would send instead of the helper's key if the host had it
# (https://code.claude.com/docs/en/env-vars, ANTHROPIC_API_KEY and
# ANTHROPIC_AUTH_TOKEN); an API run drops them from the CLI's environment.
HOST_CREDENTIALS = ("ANTHROPIC_API_KEY", "ANTHROPIC_AUTH_TOKEN")


def model_of(name):
    """The MODEL of `api/MODEL[#EFFORT]`, or None for any other name. The
    effort is the claude CLI's, as in a chain entry max/MODEL#EFFORT
    (model_chain.parse_entry); it is no part of the model the forwarder
    prices (F1152)."""
    if not isinstance(name, str):
        return None
    name = name.strip()
    if not name.startswith(API_PREFIX) or name == API_PREFIX:
        return None
    return name[len(API_PREFIX):].partition("#")[0] or None


def refusal(model, ledger=api_credit.LEDGER, key_file=KEY_FILE,
            prices=api_prices.PRICES, now=None):
    """Why a run of `model` on the route may not start, or None.

    A run may start only if the forwarder would now admit the largest
    request of `model` (api_proxy.largest_reserve_micro) as a run's
    first: under api_credit.RUN_MAX_MICRO and by api_credit.admissible,
    the forwarder's own rules. Only the moment of the launch is covered: a
    run that starts may still be refused a later request (F1430).
    ApiRoute.refusal asks it before a run, and admission.pick_view for
    the model chain's pick. `now` is a callable giving the time; `ledger`
    and `key_file` may start with ~.
    """
    ledger = os.path.expanduser(ledger)
    key_file = os.path.expanduser(key_file)
    now = now or (lambda: datetime.datetime.now(api_credit.UTC))
    if model not in prices:
        return (f"api/{model} has no price in api_prices.py, so "
                "the forwarder would refuse it")
    if not os.path.isfile(key_file):
        return f"the API key file {key_file} is missing"
    if api_credit.admissible(ledger, 0, 0, 0) == "unmeasured":
        return api_credit.unmeasured_text(ledger)
    try:
        unaudited = api_audit.refusal(ledger)
        if unaudited:
            return unaudited
        reason = api_credit.poisoned(ledger)
        if reason:
            return (f"the API credit ledger is poisoned ({reason}): see "
                    f"{ledger + api_credit.POISON_SUFFIX}")
        left = api_credit.remaining_micro(ledger, now())
        unread = api_credit.unread_micro(ledger, now())
    except api_credit.CreditError as e:
        return f"cannot read the API credit ledger: {e}"
    if left <= api_credit.MARGIN_MICRO:
        return (f"no credit left: ${left / 1e6:.2f} by the Console's "
                f"reading and the ledger since, of which "
                f"${api_credit.MARGIN_MICRO / 1e6:.2f} is kept back")
    largest = api_proxy.largest_reserve_micro(prices[model])
    reserves = f"a request of api/{model} reserves up to ${largest / 1e6:.2f}"
    if largest > api_credit.RUN_MAX_MICRO:
        return (f"{reserves}, more than the "
                f"${api_credit.RUN_MAX_MICRO / 1e6:.2f} a run may use")
    why = api_credit.admissible(ledger, left, unread, largest)
    if why == "credit":
        return (f"the credit cannot cover one request: ${left / 1e6:.2f} "
                f"left by the Console's reading and the ledger since, of "
                f"which ${api_credit.MARGIN_MICRO / 1e6:.2f} is kept back; "
                f"{reserves}")
    if why == "unread":
        return (f"the ledger holds ${unread / 1e6:.2f} that the Console has "
                f"not confirmed, and at most "
                f"${api_credit.UNREAD_MAX_MICRO / 1e6:.2f} may be: {reserves}")
    if why is not None:
        # As the forwarder: a reason this code does not know refuses too,
        # a falsy one included.
        return f"the forwarder would refuse a request: {why}"
    return None


def effort_of(name):
    """The EFFORT of `api/MODEL#EFFORT`, or None when the name has none or
    is not on the route."""
    if model_of(name) is None:
        return None
    return name.strip().partition("#")[2] or None


def conflict(name, effort):
    """Why an inline API effort contradicts --effort, or None."""
    suffix = effort_of(name)
    if suffix and effort and effort != suffix:
        return (f"{name.strip()} names effort {suffix} and "
                f"--effort names {effort}")
    return None


class ApiRoute:
    """One run's use of the API: refusal() before the run, start() and
    stop() around it, env() for the CLI, cost() after stop()."""

    def __init__(self, model, run, log_path, ledger=api_credit.LEDGER,
                 key_file=KEY_FILE,
                 prices=api_prices.PRICES, upstream=api_proxy.https_upstream,
                 now=None, audit=None):
        self.model = model
        self.run = run
        self.log_path = log_path
        self.ledger = os.path.expanduser(ledger)
        self.key_file = os.path.expanduser(key_file)
        self.prices = prices
        self.upstream = upstream
        self.now = now or (lambda: datetime.datetime.now(api_credit.UTC))
        self.audit_ledger = audit
        self.proxy = None
        self.token_written = False
        # In the run's output directory, which the sandbox binds.
        self.token_path = os.path.join(os.path.dirname(log_path),
                                       TOKEN_FILE)

    def refusal(self):
        """Why the run may not start, or None (refusal)."""
        return refusal(self.model, self.ledger, self.key_file, self.prices,
                       self.now)

    def start(self, count=True):
        """Starts the forwarder. With `count`, the run is counted as
        unaudited first, so a run that dies before its audit stays counted
        (api_audit.note_unaudited)."""
        if count:
            api_audit.note_unaudited(self.ledger)
        self.proxy = api_proxy.Proxy(
            key_file=self.key_file, ledger=self.ledger, prices=self.prices,
            upstream=self.upstream, run=self.run, log_path=self.log_path,
            now=self.now)
        self.proxy.start()
        # O_EXCL: never write the token into a file that was there (the
        # start is refused and the file stays, for stop() leaves a file this
        # run did not make), and 0600 whatever the umask.
        try:
            fd = os.open(self.token_path,
                         os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        except OSError:
            self.proxy.stop()
            raise
        self.token_written = True
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(self.proxy.token + "\n")

    def env(self):
        """The variables the CLI is started with (its child environment, not
        its argv). None of them is a secret."""
        return {
            "ANTHROPIC_BASE_URL": f"{LOOPBACK_URL}{self.proxy.port}",
            "ANTHROPIC_DEFAULT_HAIKU_MODEL": HAIKU,
            # Strips the pre-release betas, whose prices no page states, and
            # the body fields that pair with them (https://code.claude.com/
            # docs/en/env-vars, CLAUDE_CODE_DISABLE_EXPERIMENTAL_BETAS, read
            # 2026-11-08); the forwarder allows the three that remain.
            "CLAUDE_CODE_DISABLE_EXPERIMENTAL_BETAS": "1",
        }

    def cli_environ(self, environ):
        """`environ` as the CLI on this route is started with: the host's
        Anthropic credentials dropped and env() added."""
        cli = {k: v for k, v in environ.items()
               if k not in HOST_CREDENTIALS}
        cli.update(self.env())
        return cli

    def settings(self):
        """The CLI's `--settings` value: the apiKeyHelper command that
        prints the token (it names the file, not the token)."""
        return json.dumps(
            {"apiKeyHelper": "cat " + shlex.quote(self.token_path)})

    def audit(self):
        """After stop(): compare the Console's drop with the ledger.
        Returns (code, text) as console_balance.audit_ledger does."""
        audit = self.audit_ledger
        if audit is None:
            audit = console_balance.audit_ledger
        return audit(self.ledger)

    def stop(self):
        """Stops the forwarder, after each request in flight is charged. It
        may be called again, and before start()."""
        if self.proxy is not None:
            self.proxy.stop()
        if self.token_written:
            self.token_written = False
            try:
                os.unlink(self.token_path)
            except FileNotFoundError:
                pass

    def cost(self):
        """Dollars the ledger says this run spent; read after stop()."""
        return api_credit.run_spent(self.ledger, self.run)
