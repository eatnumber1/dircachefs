# Console lag measurement, 2026-11-09 (UTC)

The measurement run behind `api_credit.LAG_SEEN_SECONDS` (F633, F794).
Times are UTC. The Console is read with `console_balance.py read` (the
`promotional` figure, shown in whole cents).

| time | event |
|---|---|
| 06:04:20 | `read --record` and `audit`: $199.37 left, baseline |
| 06:04:46 | `api/claude-sonnet-5-5` request admitted (reserve $1.38884) |
| 06:04:48 | charged $0.0404275 (ledger row) |
| 06:04:57 | Console: $199.33 (the full drop) |
| 06:05:59 | $199.33 |
| 06:07:01 | $199.33 |
| 06:08:03 | $199.33 |
| 06:09:06 | $199.33 |

The lag is at most 9 s: the first read after the charge already showed it.
One sample, at cent resolution, so it is an upper bound and says nothing
about a slower moment. `LAG_SETTLE_SECONDS` is 120, at least twice it.
`LAG_SETTLE_MEASURED` is set to this date (UTC) on this one sample, which
Main accepted on 2026-11-08 (PST) for the first land; F804 adds more
samples and the lag recorded on every audit.
