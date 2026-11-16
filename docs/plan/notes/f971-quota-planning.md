# F971: quota planning

Main 453 and 459 set F971: admission counts blocked preferred work as
known future demand on a pool, so it plans each perishable pool's spend
to its reset instead of letting other work drain it first. The evidence
(Main 458): the Gemini week went from 66% to 88% in 47 minutes on
2026-11-15 with six days to its reset, while Carbon, which draws on that
pool, was unavailable most of the week. Main 513 and 514 added two
things: an idle-pool event (russ's gap at 15:4x PST) and planned wakes
(russ, 2026-11-15 ~17:00 PST: "I think that's when we can start waking
everyone at their planned times.").

## Rulings (Main 514)

- Blocked work counts as demand from its blocking mark's `until`, when
  its measured service fits between then and the pool's reset. A mark
  until cleared, or a cost not measured, reserves nothing: holding room
  for work that may never run would waste the pool (P1).
- "Could run on it" includes screens, whose entries are on no chain: any
  deferred record, waiting turn or held screen whose entry draws the
  idle pool. The case: Yubaba sat idle after F979 landed while Knuth's
  qwen3.8-27b screen, refused earlier on "no quota window for Yubaba",
  could run there; Cloudflare sat idle after its 16:00 renewal with
  gemma-4-26b waiting. Nobody restarted either until Main asked.
- The idle event goes to the owner of the work that could run there
  (its launcher or the record's notify); to Main only when no owner is
  known.
- The one-screen limit stays: it is russ's own screen rule, not pacing.
- Pacing is disabled, not deleted (russ, Main 503); F985 deletes it on
  `date:2026-12-15`, a date Main takes to russ.

## Model

`formal/admission_quota_planning.tla`: one perishable pool that resets at
`Horizon`; a preferred job B, blocked until `BUntil` (or until cleared);
lower-priority jobs that are ready; an idle pool a screen waits for. A
free pool (a zero window: Yubaba, NVIDIA, Cloudflare) qualifies from
`FreeAt`, its renewal or a landing; a perishable one (MiniMax's five-hour
and week windows, Main 515: a paid subscription, not a free pool) only
from `RampFrom`, its last ramp before its reset. One `Tick` is one
deferred sweep.

| Property | Says |
|---|---|
| `PreferredFunded` | blocked work whose block ends in time still fits |
| `Conserves` | no fitting job is refused for room nothing can use |
| `WokenAtPlannedStart` | a coordinator is woken at its planned start |
| `PlannedWorkWoken` | a coordinator with planned work is woken |
| `IdleReported` | an idle free pool's waiting work is told and runs |
| `OnePerEpisode` | one tell per idle episode |
| `NoFalseIdle` | a perishable pool is told idle only in its ramp |

The cells (`MC_admission_quota_planning*.cfg`): B blocked until 2, its
mark until cleared, its mark ending too late for its service, and a
perishable idle pool. The
broken versions under `known_bugs/`, each failing its property
(`captures/model-known-bugs.log`):

| Version | Fails |
|---|---|
| `none`: admission before F971, nothing held | `PreferredFunded` |
| `hoard`: held while the mark lasts until cleared | `Conserves` |
| `early`: woken when queued, before its start | `WokenAtPlannedStart` |
| `silent`: no idle-pool event | `IdleReported` (temporal) |
| `paid_as_free`: a perishable pool taken for free | `NoFalseIdle` |

The cells pass (`captures/model-cells.log`). The perishable cell and
`paid_as_free` came with Main 515 (`captures/model-perishable.log`).

A planned wake comes from the plan, not a timer: the deferred sweep (the
refresh unit's ExecStartPost, which already runs) wakes a coordinator at
the first sweep at or after its planned start. In the model a sweep does
not pass a planned start without sending its wakes. F971 models the
wakes; F986 builds them after F971 lands (Main 514's leave: too big for
one land with planning, the idle event and the pacing switch).
