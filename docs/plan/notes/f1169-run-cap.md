# Measured API run cap

## Intent and measurement

Let a normal Opus worker continue without reaching purchased credit. The
production path is `api_proxy.py:Handler.admit_locked`: under the ledger
flock it checks the run's settled costs and outstanding reservations, then
`api_credit.py:admissible` checks credit remaining and unread spend, before
writing the reservation. `api_proxy.py:reserve_micro` bounds input at the
highest input-side price and maximum output at the highest output price;
settlement replaces that bound with usage cost. No reservation is relaxed.

Source: read-only `.review/f1169-ledger-snapshot.jsonl`, copied by the
foreman at **2026-11-21T03:26:48Z** from
`~/.cache/dcfs/anthropic_api_ledger.jsonl`. Its **5,574 rows** span
**2026-11-08T06:44:08Z through 2026-11-20T15:53:39Z**, SHA-256
`cd52b71e89aca5f0b1f3e47da68933a538374dfd80581d1062dee2011467d362`.
The live ledger was not read.

Exact command, from the lane:

```sh
cd /home/russ/Sources/dircachefs/lanes/lane-176 && python3 -I .review/f1169-measure.py >| .review/f1169-measure.log 2>&1
```

Dollar distributions (rounded to ten decimal places for presentation):

| Model | Request reservations: count | Median | Maximum | Run settled totals: count | Median | Maximum |
|---|---:|---:|---:|---:|---:|---:|
| claude-haiku-5-5 | 91 | 0.336709 | 0.945 | 24 | 0.0066453 | 0.0283066 |
| claude-opus-5-5 | 2694 | 7.56 | 7.56 | 218 | 0.5780413 | 2.7869062 |
| claude-sonnet-5-5 | 1 | 1.38884 | 1.38884 | 1 | 0.0404275 | 0.0404275 |

Reservation means the stored `reserve_usd` of every reservation row, not
the cost row that settles it. Run totals sum `cost_usd` by (model, run),
including zero-cost replies. There are 23 mixed-model runs, so the model
totals for these runs are separate, not duplicated whole-run totals. Two
unattributed cost rows are excluded. There are no unsettled reservations
and no bound cost rows. Decimal preserves the stored JSON values, including
small floating-point artifacts. Totals are observed prefixes, not proof
that the runs completed: the old cap censors the distribution.

The throwaway, uncommitted script `.review/f1169-measure.py` was:

```python
"""Read-only measurement of the foreman's frozen ledger copy."""
import collections
import decimal
import hashlib
import pathlib
import statistics

path = pathlib.Path('.review/f1169-ledger-snapshot.jsonl')
data = path.read_bytes()
import json
rows = [json.loads(line, parse_float=decimal.Decimal)
        for line in data.splitlines()]
print('path:', path)
print('rows:', len(rows))
print('sha256:', hashlib.sha256(data).hexdigest())
print('date range:', min(r['when'] for r in rows),
      max(r['when'] for r in rows))
reserves = collections.defaultdict(list)
runs = collections.defaultdict(lambda: collections.defaultdict(decimal.Decimal))
excluded = 0
for row in rows:
    if 'reserve_usd' in row:
        reserves[row['model']].append(row['reserve_usd'])
    if 'cost_usd' in row:
        if 'model' not in row or 'run' not in row:
            excluded += 1
            continue
        runs[row['model']][row['run']] += row['cost_usd']
for model in sorted(reserves.keys() | runs.keys()):
    for label, values in [('request reserve', reserves[model]),
                          ('run settled total', list(runs[model].values()))]:
        print(model, label, 'count', len(values), 'median',
              statistics.median(values), 'max', max(values))
print('unattributed cost rows excluded:', excluded)
settled = {r['settles'] for r in rows if 'settles' in r}
print('unsettled reservations:', sum('reserve_usd' in r and
      r['id'] not in settled for r in rows))
print('bound cost rows:', sum(r.get('bound') is True for r in rows))
print('mixed-model runs:', sum(len(models) > 1 for models in
      ({run: {m for m in runs if run in runs[m]}
        for model in runs.values() for run in model}).values()))
```

## Choice and safety argument

Choose **(a)**: keep the hard spent-or-reserved admission rule and derive
`RUN_MAX_MICRO = 18_000_000`. Round up to whole dollars the observed maximum
Opus run total plus two maximum Opus reservations:
`ceil(2.7869062 + 2 * 7.56) = 18`. Two reservations provide room for one
request in flight and the next admission alongside the observed session
cost. This is an explicit concurrency allowance, not a claim that the data
proves two is a universal concurrency bound. Serial settled spend can now
reach $10.44 before a $7.56 request no longer fits, rather than $2.44.
It admits the incident's $2.79 + $7.56, and even $2.79 + 2 * $7.56.
Longer or more concurrent sessions may still hit the cap; exhausted credit,
unread spend, unaudited runs and poison remain independent refusals.

The fence being widened is the 403 run-limit check in
`api_proxy.py:Handler.admit_locked`, originally $10, explicitly chosen, not
measured, in `api_credit.py`'s module docstring. Its safety purpose is the
unread/mispricing bound in that docstring's "The margin", enforcing russ's
standing prohibition on reaching purchased balance; no separate rule file
requiring the $10 value was found. Design (b), checking settled spend alone,
would require bounding concurrent reservations and re-deriving overshoot.
It is unnecessary here: changing the measured capacity leaves the existing
hard invariant and refusal path intact.

Worst cases under the existing lag and 5% mispricing assumptions:

- One run holds at most **$18**, including all outstanding reservations;
  there is **$0** cap overshoot, even with concurrent callers under the flock.
- Three unaudited runs imply `UNREAD_MAX_MICRO = 3 * 18_000_000`, **$54**;
  admission enforces this aggregate independently of run identities.
- Hidden mispricing is at most **$2.70**; two cent-resolution readings add
  **$0.02**. Thus `MARGIN_MICRO = 2_720_000`, **$2.72**, and maximum true
  unread cost at 5% above ledger price is **$56.70**. Keeping $2.72 back
  covers that hidden difference and rounding, not the entire $56.70 again.

Checks: `tools/agents/api_credit_model_test.py:ContractTest` and
`LiveValueTest` exercise purchased-balance safety, confirmation and the lag
assumption; the new `RunCapTest` exercises the proposed hard cap and old-cap
counterexample. `tools/agents/api_audit_test.py:MarginTest` checks the unread
and margin arithmetic. Proxy regression tests exercise the incident,
the $18 boundary and independent money gates. These are bounded checks,
not a proof about future worker costs or a new measurement of MISPRICE.
