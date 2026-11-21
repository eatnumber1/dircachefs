# The grant pace model

`admission_grant_pace.tla` models the pace line of a pool whose window is a
grant: the promotional Anthropic API credit, granted 2026-11-07 and
expiring 2026-12-10 (F1152; russ, 2026-11-20: "Spend promotional
deliberately"). It reuses the turns, charges and meter readings of
[the reservation ledger](README-admission-reservation-ledger.md)
(`admission_reservation_release.tla`) and adds the time to the expiry
(`tick` of `Ticks`) and the reading the line starts from.

The line runs from the first reading at the meter's current level to the
pool's target at the expiry. Until the meter moves, the unspent share of
the time since that reading accrues; when it moves, the line starts again
from the new reading. A deciding turn is not paced, as
`admission.credit_pace_refusal` does not pace a deciding review of class
1 (see Gaps), so the meter can stand above a line drawn from the window's start.

## Source map

| Model | Source in `tools/agents/admission.py` |
|---|---|
| `RebasedLine` | `credit_line` |
| `anchorTick`, `anchorUsed` | `credit_anchor`: the first reading at the latest reading's level |
| `Allowed` | `budget_refusal` (the target) and `credit_pace_refusal` |
| `WindowLine` (variant `window`) | `pace_line`, the line from the window's start |
| `Paced` | `pace_exempt`, the deciding exemption of `credit_pace_refusal` (`pace_refusal` widens it by `week_pace_exempt`, a stopgap until F985) |

## What is checked

`MC_admission_grant_pace.cfg` (two coordinators, two turns each, c1's
deciding; a target of 8, four ticks) checks that every turn that is not
deciding is admitted only under the line from the last reading
(`GrantPaced`), that a turn that fits under the target and that line is
admitted whatever a line from the window's start says
(`NotHeldByWindowLine`), and that a waiting turn is admitted unless the spend
leaves it no room under the target (`GrantTurnAdmitted`, under fairness).

Two known bugs are main's code before F1152:

- `known_bugs/admission_grant_pace_window.cfg`: the pool paced by the line
  from the window's start, as `pace_refusal` paced a credit pool that
  `pools_of` reached by `routes`. Deciding turns put the meter at 4 by tick
  0; at tick 2 the window's line is 4 and the turn waits, where the line
  from the reading is 6 (`NotHeldByWindowLine`).
- `known_bugs/admission_grant_pace_unpaced.cfg`: the pool not paced at all,
  as `pace_refusal` exempted a pool whose `providers` list `api`, taking it
  for a bought credit (`GrantPaced`).

## Gaps

The model has one pool and no reset: the grant ends at `Ticks` and the
model stops there. The other refusals of `admission.admit` (concurrency,
the screen rule, preferred work, the chain holds) are
[the combined model's](README-admission.md). The history's horizon, which
bounds how old the anchor can be, is not modelled: an older anchor than the
history holds is taken as its oldest reading at that level, which accrues
less, not more.

The model exempts every deciding turn from the line
(`Paced(c) == c \notin Deciding`), while the code exempts only a deciding
review of class 1 or of no class (`admission.pace_exempt`, which
`credit_pace_refusal` calls): a deciding review of class 2 or more is paced
there. The model has no classes: such a review stands for one of its turns
outside `Deciding`, which `GrantPaced` checks under the line, and that the
code draws the exemption by class is checked by
`admission_test.CreditPaceTest.test_a_deciding_review_of_class_1_is_not_paced`,
not by the model.
