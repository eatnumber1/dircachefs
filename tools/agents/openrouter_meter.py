# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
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

The module also meters DeepSeek's own prepaid balance (read 2026-10-26):
https://api-docs.deepseek.com/api/get-user-balance
GET https://api.deepseek.com/user/balance with `Authorization: Bearer KEY`
answers {"is_available": bool, "balance_infos": [{"currency": "CNY" | "USD",
"total_balance": "50.00", "granted_balance": ..., "topped_up_balance": ...}]},
the amounts as strings, one entry per currency. The USD entry is the balance;
an account with no USD entry, a bad amount or is_available false is an error,
never an invented balance. The price table and job bounds are below.
"""

import argparse
import dataclasses
import datetime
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
DEEPSEEK_API = 'https://api.deepseek.com/'
# A remote HTTP server that stops answering sends no event. As documented by
# urllib.request.urlopen's timeout parameter, this bounds each blocking socket
# operation, not the whole request:
# https://docs.python.org/3/library/urllib.request.html#urllib.request.urlopen
# Keep the other harness meters' 15 s (opencode_go.py); a timeout fails the
# meter read, so paid work is refused. The 15 s is a bound on waiting, not a
# measurement; russ approved 2026-11-05 (F485: one timeout per external call,
# no retry).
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


def read_credential(path, integration_id='openrouter'):
    """Read OpenCode's active key, using Credential.Service's row ordering."""
    try:
        con = sqlite3.connect('file:%s?mode=ro' % urllib.parse.quote(path),
                              uri=True, timeout=0)
        try:
            row = con.execute(
                "SELECT value FROM credential WHERE integration_id = ? "
                "AND active = 1 ORDER BY time_created DESC, "
                "id DESC LIMIT 1", (integration_id,)).fetchone()
        finally:
            con.close()
    except sqlite3.Error:
        raise OpenrouterMeterError(
            'cannot read OpenCode credential database') from None
    if row is None:
        raise OpenrouterMeterError(
            'no active %s credential' % integration_id)
    try:
        value = json.loads(row[0])
    except (ValueError, TypeError):
        raise OpenrouterMeterError(
            '%s credential is not JSON' % integration_id) from None
    token = value.get('key') if isinstance(value, dict) else None
    if (not isinstance(value, dict) or value.get('type') != 'key'
            or not isinstance(token, str)
            or not re.fullmatch(r'[\x21-\x7e]+', token)):
        raise OpenrouterMeterError(
            '%s credential is not a valid API key' % integration_id)
    return Credential(token)


class RefuseRedirects(urllib.request.HTTPRedirectHandler):
    """A redirect must not forward the Authorization header elsewhere."""

    def redirect_request(self, *args, **kwargs):
        return None


def fetch(endpoint, credential=None, urlopen=None, api=API,
          name='OpenRouter'):
    headers = {'Accept': 'application/json'}
    if credential is not None:
        headers['Authorization'] = 'Bearer ' + credential.token
    try:
        request = urllib.request.Request(api + endpoint, headers=headers)
        open_ = urlopen or urllib.request.build_opener(RefuseRedirects()).open
        with open_(request, timeout=TIMEOUT_S) as response:
            return response.read().decode('utf-8')
    except urllib.error.HTTPError as e:
        raise OpenrouterMeterError('%s /%s: HTTP %d' % (
            name, endpoint, e.code)) from None
    except Exception as e:
        # Transport exceptions can quote a refused header or a response body.
        raise OpenrouterMeterError('%s /%s: request failed (%s)' % (
            name, endpoint, type(e).__name__)) from None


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
            if not math.isfinite(price):
                raise ValueError()
        except (KeyError, TypeError, ValueError):
            raise OpenrouterMeterError(
                'OpenRouter model has invalid output pricing') from None
        # A router (openrouter/auto, nvidia/switchyard) is priced "-1": the
        # model it routes to sets the price (GET /api/v1/models,
        # 2026-11-10). It has no list price, so a launch naming one is
        # refused for having no price; the rest of the catalog still loads.
        if price >= 0:
            prices[name] = price
    return prices


def read_models(urlopen=None):
    return parse_models(fetch('models', urlopen=urlopen))


def parse_deepseek_balance(text):
    """The USD balance of a /user/balance response, in dollars."""
    try:
        obj = json.loads(text)
    except (ValueError, TypeError):
        raise OpenrouterMeterError('DeepSeek response is not JSON') from None
    if not isinstance(obj, dict) or not isinstance(
            obj.get('is_available'), bool):
        raise OpenrouterMeterError('DeepSeek response has no is_available')
    if not obj['is_available']:
        raise OpenrouterMeterError('DeepSeek reports the account unavailable')
    infos = obj.get('balance_infos')
    if not isinstance(infos, list):
        raise OpenrouterMeterError('DeepSeek balance_infos is not an array')
    usd = [i for i in infos if isinstance(i, dict)
           and i.get('currency') == 'USD']
    if len(usd) != 1:
        raise OpenrouterMeterError('DeepSeek has no single USD balance')
    raw = usd[0].get('total_balance')
    try:
        if not isinstance(raw, str):
            raise ValueError()
        balance = float(raw)
        if not math.isfinite(balance) or balance < 0:
            raise ValueError()
    except ValueError:
        raise OpenrouterMeterError(
            'DeepSeek total_balance is not a nonnegative amount') from None
    return dict(balance=balance, balance_source='deepseek /user/balance')


def read_deepseek_status(path, urlopen=None):
    credential = read_credential(path, 'deepseek')
    return parse_deepseek_balance(fetch(
        'user/balance', credential, urlopen, DEEPSEEK_API, 'DeepSeek'))


def format_deepseek_status(status):
    return 'DeepSeek balance $%.4f (%s)\n' % (
        status['balance'], status['balance_source'])


# DeepSeek's prices, deepseek-v4-pro, dollars per million tokens, off-peak
# first (https://api-docs.deepseek.com/quick_start/pricing, read 2026-10-26).
# "Off-peak rates are half of the peak rates. Peak hours are 01:00 - 04:00 and
# 06:00 - 10:00 UTC, Monday through Friday, excluding Chinese public
# holidays. All other hours are off-peak."
DEEPSEEK_OFF_PEAK = dict(label='off-peak', cache_hit=0.022, cache_miss=0.66,
                         output=1.98)
DEEPSEEK_PEAK = dict(label='peak', cache_hit=0.044, cache_miss=1.32,
                     output=3.96)
DEEPSEEK_PEAK_HOURS = (1, 2, 3, 6, 7, 8, 9)
# The holiday calendar is not knowable here, so every weekday hour in the
# windows counts as peak: the estimate can only be too high, never too low.
DEEPSEEK_WEEKDAYS = 5

# Upper bounds for one job, in tokens: the largest figures among the ledger's
# deepseek-v4-pro rows (the dispatch ledger, 2026-10-26). Nothing is
# estimated from them; they are the most any such job has used. A read-only
# job (review, fact check): input from 11f50b67, output and cache reads from
# dbc68e24. The one orchestrated worker job on the model is c8105bef.
DEEPSEEK_REVIEW_JOB = dict(cache_hit=3_961_600, cache_miss=389_064,
                           output=22_277)
DEEPSEEK_WORKER_JOB = dict(cache_hit=71_221_248, cache_miss=537_598,
                           output=118_190)
# The longest rows by duration_s: the read-only 4fa86b6a ran 517 s (the longer
# dbc68e24 ran 380 s) and the orchestrated c8105bef 6338 s.
DEEPSEEK_REVIEW_SECONDS = 517
DEEPSEEK_WORKER_SECONDS = 6338


def deepseek_is_peak(when):
    when = when.astimezone(datetime.timezone.utc)
    return (when.weekday() < DEEPSEEK_WEEKDAYS
            and when.hour in DEEPSEEK_PEAK_HOURS)


def deepseek_prices(when):
    """The price table in force at `when`."""
    return dict(DEEPSEEK_PEAK if deepseek_is_peak(when)
                else DEEPSEEK_OFF_PEAK)


def deepseek_job_cost(job, when, duration_s=0):
    """An upper bound in dollars for `job` ({cache_hit, cache_miss, output}
    tokens) started at `when`: priced at the peak rates when any hour of
    [when, when + duration_s] is a peak hour."""
    hour = when.astimezone(datetime.timezone.utc).replace(
        minute=0, second=0, microsecond=0)
    end = when + datetime.timedelta(seconds=duration_s)
    prices = DEEPSEEK_OFF_PEAK
    while hour <= end:
        if deepseek_is_peak(hour):
            prices = DEEPSEEK_PEAK
            break
        hour += datetime.timedelta(hours=1)
    return sum(job[k] * prices[k] for k in ('cache_hit', 'cache_miss',
                                            'output')) / 1_000_000


def format_status(status):
    return ('OpenRouter balance $%.4f (%s); spent today $%.4f (UTC)\n' % (
        status['balance'], status['balance_source'], status['usage_daily']))


def parse_free_requests(text):
    """Returns (used, limit): the account's :free requests today (UTC).

    /key's free_model_daily_requests counts them for the whole account,
    every :free model together: "recorded so far in the current UTC day",
    against those "allowed per UTC day"
    (https://openrouter.ai/docs/api-reference/limits.md, read 2026-11-10),
    so the reset at the next 00:00 UTC is inferred, not stated.
    """
    free = key_data(text).get('free_model_daily_requests')
    if not isinstance(free, dict):
        raise OpenrouterMeterError(
            'OpenRouter key data has no free_model_daily_requests')
    used, limit = number(free, 'used'), number(free, 'limit')
    if limit == 0:
        raise OpenrouterMeterError('OpenRouter free request limit is 0')
    return used, limit


def format_free(used, limit, now):
    """The line a chain's meter reads: the day's share used, and the reset."""
    reset = (now.astimezone(datetime.timezone.utc).date()
             + datetime.timedelta(days=1))
    return 'free  %.1f%% used  resets %sT00:00:00Z\n' % (
        100.0 * used / limit, reset.isoformat())


def main(argv, stdout=None, stderr=None, urlopen=None, environ=None,
         now=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--db',
                        help="OpenCode's database (default: under $HOME)")
    parser.add_argument('--provider', choices=('openrouter', 'deepseek'),
                        default='openrouter')
    parser.add_argument('--json', action='store_true')
    parser.add_argument(
        '--free', action='store_true',
        help="print the account's :free requests used today and the reset "
        "(OpenRouter only)")
    try:
        args = parser.parse_args(argv)
    except SystemExit as e:
        return e.code
    environ = os.environ if environ is None else environ
    if args.free and args.provider != 'openrouter':
        (stderr or sys.stderr).write(
            'openrouter_meter: --free reads OpenRouter only\n')
        return 2
    if args.free:
        try:
            path = args.db or db_path(environ.get('HOME', '/'))
            used, limit = parse_free_requests(
                fetch('key', read_credential(path), urlopen))
        except OpenrouterMeterError as e:
            (stderr or sys.stderr).write('openrouter_meter: %s\n' % e)
            return 1
        (stdout or sys.stdout).write(format_free(
            used, limit,
            now or datetime.datetime.now(datetime.timezone.utc)))
        return 0
    try:
        read = (read_deepseek_status if args.provider == 'deepseek'
                else read_status)
        status = read(args.db or db_path(environ.get('HOME', '/')), urlopen)
    except OpenrouterMeterError as e:
        (stderr or sys.stderr).write('openrouter_meter: %s\n' % e)
        return 1
    show = (format_deepseek_status if args.provider == 'deepseek'
            else format_status)
    (stdout or sys.stdout).write(json.dumps(status) + '\n' if args.json
                                else show(status))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
