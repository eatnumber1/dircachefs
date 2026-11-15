# The admission model

`admission.tla` models the rule of `tools/agents/admission.py`.
A job needs a free slot in its pool and a pool below its ceiling
(`admission.pool_target`: the target less russ's reserve, scaled by the time
left, and the ramp target in the pool's last `ramp_hours`). The meter makes
the ceiling true or false at any time (`full`); the model does not follow
the meter's readings.

F941 (Main 370/379) removed the burn budget and a deciding job's burn
exemption from production, and from this model. A job is refused at a
pool's ceiling or concurrency limit, for a shared reservation or a chain's
hold, or for a preferred-work witness; the reservations and holds are
modelled in [the reservation ledger](README-admission-reservation-ledger.md)
and [the quota references](README-admission-quota-reference.md). The other
refusals are not modelled (Gaps).

## Source map

| Model | Source in `tools/agents/admission.py` |
|---|---|
| `Limit`, `running` | `concurrency_refusal`: jobs running on the pool's providers |
| `full` | `budget_refusal`: `used_pct` at or past `pool_target` |
| `Claim` | foreman's one `admission_refusal` call, then the start |

## What is checked

`MC_admission.cfg` (three jobs, limit 1) checks the limit (`WithinLimit`),
that no job starts at the ceiling (`NothingStartsAtCeiling`) and that a job
is refused only for a full pool or the ceiling (`RefusedOnlyWhenFull`, a
property of the refusal step).

## Gaps

Production also refuses for what this model leaves out. A live
`model_chain` mark on the model or its provider (and, unless `--deciding`,
its provider's `@non-deciding` mark) refuses the job
(`admission.mark_refusal`). Every input that gives no answer is refused and
not modelled: the source is `admission.main`'s `InputError` and
`NOT_CAPACITY` paths and the functions they cite (`read_pools`,
`read_history`, `read_classes`, the `--queued` parser, the reservation
ledger, `ledger_refusal` for the API credit ledger, `mark_refusal` for an
unreadable marks file, `budget_refusal` for a stale, missing or invalid
reading and `concurrency_refusal` for an invalid limit), not a list kept
here.

The check and the start are one step: the count comes from `/proc`, so a
starter that is still checking is already counted, and the model has no
check-then-start race. The count has two real gaps, both row F531's and not
modelled: two foremen that start together can each see the other and both be
refused (a liveness property, to check under fairness), and a foreman in a
lane sandbox sees only its own PID namespace, so the limit can be overshot.
