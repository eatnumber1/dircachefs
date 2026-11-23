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
from the new reading. A deciding turn the pace gate passes is not
paced, so the meter can stand above a line drawn from the window's start.
The design's gate (`PaceGate = "deciding"`) passes every deciding turn;
the code's (`"credit"`, F1213) only a deciding claim of class 1 or of no
class, as `admission.credit_pace_refusal` asks `admission.pace_exempt`.

## Source map

| Model | Source in `tools/agents/admission.py` |
|---|---|
| `RebasedLine` | `credit_line` |
| `anchorTick`, `anchorUsed` | `credit_anchor`: the first reading at the latest reading's level |
| `Allowed` | `budget_refusal` (the target) and `credit_pace_refusal` |
| `WindowLine` (variant `window`) | `pace_line`, the line from the window's start |
| `Paced` | `pace_exempt`, the deciding exemption of `credit_pace_refusal` (`pace_refusal` widens it by `week_pace_exempt`, a stopgap until F985) |
| `PassesGate` (`PaceGate = "credit"`) | `claim_pace_exempt`: a deciding claim of class 1 (`ClassOne`) or of no class (`Classless`) |
| `PassesGate` (`PaceGate = "week"`) | `claim_week_pace_exempt`, which also passes a deciding launch (`Launches`) of any class |

## What is checked

`MC_admission_grant_pace.cfg` (two coordinators, two turns each, c1's
deciding; a target of 8, four ticks, under the design's gate
`"deciding"`) checks that every paced turn, here one that is not deciding,
is admitted only under the line from the last reading (`GrantPaced`), that
a turn that fits under the target and that line is admitted whatever a line
from the window's start says (`NotHeldByWindowLine`), and that a waiting turn
is admitted unless the spend leaves it no room under the target
(`GrantTurnAdmitted`, under fairness).

Two known bugs are main's code before F1152:

- `known_bugs/admission_grant_pace_window.cfg`: the pool paced by the line
  from the window's start, as `pace_refusal` paced a credit pool that
  `pools_of` reached by `routes`. Deciding turns put the meter at 4 by tick
  0; at tick 2 the window's line is 4 and the turn waits, where the line
  from the reading is 6 (`NotHeldByWindowLine`).
- `known_bugs/admission_grant_pace_unpaced.cfg`: the pool not paced at all,
  as `pace_refusal` exempted a pool whose `providers` list `api`, taking it
  for a bought credit (`GrantPaced`).

`MC_admission_grant_pace_class_gate.cfg` (F1213) checks the code's class
gate: three deciding coordinators of two turns each, c1's launches of
class 2, c2's launches of no class and c3's turns of class 1. A claim of
class 2 or worse is admitted only under the line from the last reading
(`CreditClassHeld`), and a deciding claim of class 1 or of no class that
fits under the target is admitted (`CreditClassPasses`), besides the three
properties above. It is the largest cell here (250,038 distinct states,
recorded in `tlc_measured.tsv`). Two known bugs break the gate:

- `known_bugs/admission_grant_pace_week_gate.cfg`: the week pools' gate on
  the credit, which passes c1's deciding launch of class 2 at tick 0, above
  the line (`CreditClassHeld`).
- `known_bugs/admission_grant_pace_class_one_only.cfg`: a gate that paces
  the no-class case, which holds c2's deciding launch under the line
  (`CreditClassPasses`).

## Gaps

The model has one pool and no reset: the grant ends at `Ticks` and the
model stops there. The other refusals of `admission.admit` (concurrency,
the screen rule, preferred work, the chain holds) are
[the combined model's](README-admission.md). The history's horizon, which
bounds how old the anchor can be, is not modelled: an older anchor than the
history holds is taken as its oldest reading at that level, which accrues
less, not more.

The class gate models the code's stopgap, not the goal: it converges to
the design's exemption or goes with pacing under F985, and the class-gate
cell and its known bugs go with it. A pool no chain draws, which
`pace_exempt` also exempts, is not modelled: the credit here is chained.
