# SPDX-License-Identifier: MIT
"""OpenRouter's own dollars, not OpenCode's client-side estimate.

API contracts (read 2026-10-24):
https://openrouter.ai/docs/api-reference/limits
https://openrouter.ai/docs/api/api-reference/api-keys/get-current-key
https://openrouter.ai/docs/api/api-reference/credits/get-credits
https://openrouter.ai/docs/api/api-reference/models/get-models

/key supplies usage and usage_daily (current UTC day), and an optional key
limit. Without a limit it does not supply account credits: /credits supplies
total_credits and total_usage, and requires a management key. A refusal there
is an error, not an invented balance. Model pricing.completion is USD/token.
No credential or raw response is written by this module.
"""

import argparse
import dataclasses
import json
import math
import os
import re
import sqlite3
import sys
import urllib.error
import urllib.parse
import urllib.request

API = 'https://openrouter.ai/api/v1/'
# A remote HTTP server that stops answering sends no event. As documented by
# urllib.request.urlopen's timeout parameter, this bounds each blocking socket
# operation, not the whole request:
# https://docs.python.org/3/library/urllib.request.html#urllib.request.urlopen
# Keep the other harness meters' 15 seconds (opencode_go.py); a timeout fails
# the meter read, so paid work is refused.
TIMEOUT_S = 15
# russ, 2026-10-24: "Sounds good" to the OpenRouter guardrails plan;
# these are dollars, not quotas.
BALANCE_FLOOR = 10
DAILY_CAP = 5
OUTPUT_CAP = 2 / 1_000_000


class OpenrouterMeterError(Exception):
    """A safe-to-print error; never includes response or credential text."""


@dataclasses.dataclass(frozen=True)
class Credential:
    token: str = dataclasses.field(repr=False)


def db_path(home):
    return os.path.join(home, '.local', 'share', 'opencode', 'opencode.db')


def read_credential(path):
    """Read OpenCode's active key, using Credential.Service's row ordering."""
    try:
        con = sqlite3.connect('file:%s?mode=ro' % urllib.parse.quote(path),
                              uri=True, timeout=0)
        try:
            row = con.execute(
                "SELECT value FROM credential WHERE integration_id = "
                "'openrouter' AND active = 1 ORDER BY time_created DESC, "
                "id DESC LIMIT 1").fetchone()
        finally:
            con.close()
    except sqlite3.Error:
        raise OpenrouterMeterError(
            'cannot read OpenCode credential database') from None
    if row is None:
        raise OpenrouterMeterError('no active openrouter credential')
    try:
        value = json.loads(row[0])
    except (ValueError, TypeError):
        raise OpenrouterMeterError(
            'openrouter credential is not JSON') from None
    token = value.get('key') if isinstance(value, dict) else None
    if (not isinstance(value, dict) or value.get('type') != 'key'
            or not isinstance(token, str)
            or not re.fullmatch(r'[\x21-\x7e]+', token)):
        raise OpenrouterMeterError(
            'openrouter credential is not a valid API key')
    return Credential(token)


class RefuseRedirects(urllib.request.HTTPRedirectHandler):
    """A redirect must not forward the Authorization header elsewhere."""

    def redirect_request(self, *args, **kwargs):
        return None


def fetch(endpoint, credential=None, urlopen=None):
    headers = {'Accept': 'application/json'}
    if credential is not None:
        headers['Authorization'] = 'Bearer ' + credential.token
    try:
        request = urllib.request.Request(API + endpoint, headers=headers)
        open_ = urlopen or urllib.request.build_opener(RefuseRedirects()).open
        with open_(request, timeout=TIMEOUT_S) as response:
            return response.read().decode('utf-8')
    except urllib.error.HTTPError as e:
        raise OpenrouterMeterError('OpenRouter /%s: HTTP %d' % (
            endpoint, e.code)) from None
    except Exception as e:
        # Transport exceptions can quote a refused header or a response body.
        raise OpenrouterMeterError('OpenRouter /%s: request failed (%s)' % (
            endpoint, type(e).__name__)) from None


def data_of(text):
    try:
        obj = json.loads(text)
    except (ValueError, TypeError):
        raise OpenrouterMeterError('OpenRouter response is not JSON') from None
    if not isinstance(obj, dict) or 'data' not in obj:
        raise OpenrouterMeterError('OpenRouter response has no data')
    return obj['data']


def number(obj, key):
    value = obj.get(key)
    if (isinstance(value, bool) or not isinstance(value, (int, float))
            or not math.isfinite(value) or value < 0):
        raise OpenrouterMeterError(
            'OpenRouter %s is not a nonnegative number' % key)
    return value


def key_data(text):
    data = data_of(text)
    if not isinstance(data, dict) or 'limit' not in data:
        raise OpenrouterMeterError('OpenRouter key data has no limit')
    return data


def parse_status(text, credits=None):
    data = key_data(text)
    usage = number(data, 'usage')
    daily = number(data, 'usage_daily')
    limit = data['limit']
    if limit is not None:
        balance = number(data, 'limit') - usage
        source = 'key limit'
    else:
        if credits is None:
            raise OpenrouterMeterError('unlimited key needs account /credits')
        account = data_of(credits)
        if not isinstance(account, dict):
            raise OpenrouterMeterError(
                'OpenRouter credits data is not an object')
        balance = (number(account, 'total_credits')
                   - number(account, 'total_usage'))
        source = 'account credits'
    return dict(balance=balance, balance_source=source, usage=usage,
                usage_daily=daily, limit=limit)


def read_status(path, urlopen=None):
    credential = read_credential(path)
    text = fetch('key', credential, urlopen)
    credits = (fetch('credits', credential, urlopen)
               if key_data(text)['limit'] is None else None)
    return parse_status(text, credits)


def parse_models(text):
    models = data_of(text)
    if not isinstance(models, list):
        raise OpenrouterMeterError('OpenRouter models data is not an array')
    prices = {}
    for model in models:
        try:
            name = model['id']
            raw = model['pricing']['completion']
            if (not isinstance(name, str) or not name
                    or not isinstance(raw, str)):
                raise ValueError()
            price = float(raw)
            if not math.isfinite(price) or price < 0:
                raise ValueError()
        except (KeyError, TypeError, ValueError):
            raise OpenrouterMeterError(
                'OpenRouter model has invalid output pricing') from None
        prices[name] = price
    return prices


def read_models(urlopen=None):
    return parse_models(fetch('models', urlopen=urlopen))


def format_status(status):
    return ('OpenRouter balance $%.4f (%s); spent today $%.4f (UTC)\n' % (
        status['balance'], status['balance_source'], status['usage_daily']))


def main(argv, stdout=None, stderr=None, urlopen=None, environ=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--db',
                        help="OpenCode's database (default: under $HOME)")
    parser.add_argument('--json', action='store_true')
    try:
        args = parser.parse_args(argv)
    except SystemExit as e:
        return e.code
    environ = os.environ if environ is None else environ
    try:
        status = read_status(args.db or db_path(environ.get('HOME', '/')),
                             urlopen)
    except OpenrouterMeterError as e:
        (stderr or sys.stderr).write('openrouter_meter: %s\n' % e)
        return 1
    (stdout or sys.stdout).write(json.dumps(status) + '\n' if args.json
                                else format_status(status))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
