# SPDX-License-Identifier: MIT
"""foreman's `api/MODEL` route: the Claude CLI on the Anthropic API through
the local spend-capped forwarder, api_proxy.py (plan step F633, slice M2 of
the model-routes effort).

`--model api/claude-opus-5-5` runs the claude backend on `claude-opus-5-5`.
It differs from a subscription run in three ways, all here: the CLI's
environment names the forwarder, so its requests are priced and charged to
the credit ledger (api_credit.py); the forwarder lives for the run
(start, stop); and the run's cost is what the ledger says the run spent.

The forwarder's token reaches the CLI in the child's environment only,
never in argv. This module never reads the API key: api_proxy reads it per
request, and refusal() only checks that the file exists. The route is
reached by this prefix alone and is on no model_chain default chain.
"""

import datetime
import os
import sys

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import api_credit  # noqa: E402
import api_prices  # noqa: E402
import api_proxy  # noqa: E402

API_PREFIX = "api/"
KEY_FILE = "~/.config/dcfs/anthropic.key"
# What the run's tokens.json names as the source of its cost.
SOURCE = "Anthropic API credit ledger (api_proxy)"
# The CLI's background calls go to its Haiku model, and the forwarder prices
# only the models in api_prices.PRICES (https://code.claude.com/docs/en/
# env-vars, ANTHROPIC_DEFAULT_HAIKU_MODEL, read 2026-11-07).
HAIKU = "claude-haiku-5-5"
LOOPBACK_URL = "http://127.0.0.1:"


def model_of(name):
    """The MODEL of `api/MODEL`, or None for any other name."""
    if not isinstance(name, str):
        return None
    name = name.strip()
    if not name.startswith(API_PREFIX) or name == API_PREFIX:
        return None
    return name[len(API_PREFIX):]


class ApiRoute:
    """One run's use of the API: refusal() before the run, start() and
    stop() around it, env() for the CLI, cost() after stop()."""

    def __init__(self, model, run, log_path, ledger=api_credit.LEDGER,
                 key_file=KEY_FILE, ceiling_usd=api_credit.CREDIT_USD,
                 prices=api_prices.PRICES, upstream=api_proxy.https_upstream,
                 now=None):
        self.model = model
        self.run = run
        self.log_path = log_path
        self.ledger = os.path.expanduser(ledger)
        self.key_file = os.path.expanduser(key_file)
        self.ceiling_usd = ceiling_usd
        self.prices = prices
        self.upstream = upstream
        self.now = now or (lambda: datetime.datetime.now(api_credit.UTC))
        self.proxy = None

    def refusal(self):
        """Why the run may not start, or None."""
        if self.model not in self.prices:
            return (f"api/{self.model} has no price in api_prices.py, so "
                    "the forwarder would refuse it")
        if not os.path.isfile(self.key_file):
            return f"the API key file {self.key_file} is missing"
        try:
            reason = api_credit.poisoned(self.ledger)
            if reason:
                return (f"the API credit ledger is poisoned ({reason}): see "
                        f"{self.ledger + api_credit.POISON_SUFFIX}")
            start, end = api_credit.period(self.now())
            spent = api_credit.spent(self.ledger, start, end)
        except api_credit.CreditError as e:
            return f"cannot read the API credit ledger: {e}"
        if spent >= self.ceiling_usd:
            return (f"no credit left: ${spent:.2f} spent or reserved of "
                    f"${self.ceiling_usd:.2f} this period")
        return None

    def start(self):
        self.proxy = api_proxy.Proxy(
            key_file=self.key_file, ledger=self.ledger, prices=self.prices,
            ceiling_usd=self.ceiling_usd, upstream=self.upstream,
            run=self.run, log_path=self.log_path, now=self.now)
        self.proxy.start()

    def env(self):
        """The variables the CLI is started with (its child environment, not
        its argv)."""
        return {
            "ANTHROPIC_BASE_URL": f"{LOOPBACK_URL}{self.proxy.port}",
            "ANTHROPIC_API_KEY": self.proxy.token,
            "ANTHROPIC_DEFAULT_HAIKU_MODEL": HAIKU,
        }

    def stop(self):
        """Stops the forwarder, after each request in flight is charged. It
        may be called again, and before start()."""
        if self.proxy is not None:
            self.proxy.stop()

    def cost(self):
        """Dollars the ledger says this run spent; read after stop()."""
        return api_credit.run_spent(self.ledger, self.run)
