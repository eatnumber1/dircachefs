# The admission model

`admission.tla` models the rule of `tools/agents/admission.py`.
A job needs a free slot in its pool and a pool below its ceiling (the target
less russ's reserve); an ordinary job also needs a budget that fits; a deciding
job (a land-gating review) skips only the burn-rate refusal, never the
ceiling. The meter makes the budget and the ceiling true or false at any
time (`over`, `full`); the model does not follow the burn rate or the
six-hour window.

F941 (Main 370/379) removed the burn budget from production: fit work is
refused only at a pool's ceiling, at its concurrency limit, for a shared
reservation or a chain's hold, or for a preferred-work witness. `over` and
`OrdinaryNeverOverBudget` now model a refusal production no longer makes;
the reservations and holds are modelled in
[the reservation ledger](README-admission-reservation-ledger.md) and
[the quota references](README-admission-quota-reference.md).

## Source map

| Model | Source in `tools/agents/admission.py` |
|---|---|
| `Limit`, `running` | `concurrency_refusal`: jobs running on the pool's providers |
| `over` | none since F941 (the burn plus the cost over a budget) |
| `full` | `budget_refusal`: `used_pct` at or past `pool_target` |
| `Deciding` | none since F941: a deciding job has no exemption left |
| `Claim` | foreman's one `admission_refusal` call, then the start |

## What is checked

`MC_admission.cfg` (three jobs, one deciding, limit 1) checks the limit
(`WithinLimit`), that no job starts at the ceiling (`NothingStartsAtCeiling`),
that no ordinary job starts over budget (`OrdinaryNeverOverBudget`) and that
a deciding job is refused only for a full pool or the ceiling
(`DecidingRefusedOnlyWhenFull`, a property of the refusal step).

## Gaps

The check and the start are one step: the count comes from `/proc`, so a
starter that is still checking is already counted, and the model has no
check-then-start race. The count has two real gaps, both row F531's and not
modelled: two foremen that start together can each see the other and both be
refused (a liveness property, to check under fairness), and a foreman in a
lane sandbox sees only its own PID namespace, so the limit can be overshot.
