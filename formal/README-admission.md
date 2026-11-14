# The admission model

`admission.tla` models the rule of `tools/agents/admission.py`.
A job needs a free slot in its pool and a pool below its ceiling (the target
less russ's reserve). The meter makes the ceiling true or false at any time
(`full`); the model does not follow the meter's readings.

F941 (Main 370/379) removed the burn budget and the deciding exemption from
production, and from this model: fit work is refused only at a pool's
ceiling, at its concurrency limit, for a shared reservation or a chain's
hold, or for a preferred-work witness. The reservations and holds are
modelled in [the reservation ledger](README-admission-reservation-ledger.md)
and [the quota references](README-admission-quota-reference.md).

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

The check and the start are one step: the count comes from `/proc`, so a
starter that is still checking is already counted, and the model has no
check-then-start race. The count has two real gaps, both row F531's and not
modelled: two foremen that start together can each see the other and both be
refused (a liveness property, to check under fairness), and a foreman in a
lane sandbox sees only its own PID namespace, so the limit can be overshot.
