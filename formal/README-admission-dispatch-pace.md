# The dispatch pace model

`admission_dispatch_pace.tla` models the Claude week's pace line beside the
turns that route work to idle worker pools (F1263). One seat pool, the
Claude week, pays every coordinator's turns. A coordinator's turn routes
worker jobs to the pools of `WorkerPools`; `Feeders` are the coordinators
whose work routes there at all. The seat has a ceiling (`Target`) and a
pace line (`Line`). `Holder`'s chain holds `Hold` points of the seat for
its dependent jobs: every other turn counts them under the ceiling, and the
holder may spend them. `Draws` are the sets of worker pools a worker job
draws together (F1264): ChatGPT Plus's five-hour and week windows are one
set. `Blocked` are the pools whose route refuses every job, as the
Anthropic API credit's does while `ApiRoute.refusal` refuses.
`SelfDraws` are the pools `SelfDrawer`'s own turn draws, as a turn on
`seat/shared` draws Shared: its turn takes their one slot itself.

## The rule

The rule is the F1263 bullet of
[pace week pools until planning](/docs/rules/process/pace-week-pools-until-planning.md),
with Main's two bounds, made tighter by F1264. The model checks them as:

1. The bound on exempt turns at a time: `OneExemptPerIdleSlot`. An exempt
   turn holds the slot of every pool drawn with its own (`Covers`), and a
   pool in `Blocked` is never free (`ExemptOnlyDrawable`), nor one drawn
   with a pool whose slot the judged turn itself takes (Main, 2026-11-28,
   row F1264; `ExemptNotSelfDrawn`).
2. Exemption follows dispatch: `ExemptionFollowsDispatch`. It is per
   coordinator (the F1264 outage): while an exempt turn of it fed nothing,
   no pool is eligible for it, until a turn of it launches on any worker
   pool.

## How admission knows it

`admission.idle_worker_pools` gives the pools a turn may pass the line
for.

- The turn is a coordinator's: its job kind is `turn/*`, and its seat is
  named by `--session-state` and `--chain-from`.
- Its queued messages are the fit work, since admission cannot read which
  worker job a message becomes.
- A worker pool is one some `model_chains` entry draws and the turn does
  not.
- The pool is free (`Free`) when no admitted job runs on it and no open
  reservation or live exempt turn holds its slot (`busy` and `turn`). The
  model has one slot per pool; the code counts the held slots against the
  pool's concurrency, and a pool with no concurrency is free only when
  nothing holds it.
- The pools drawn with it (`Covers`, `admission.co_drawn`) are those any
  chained model of it draws. Each of them must be free, one the turn
  draws counting the turn itself as one more slot held (`Own`); an open
  exempt turn for any pool holds all the pools drawn with it, the judged
  turn's own among them (`Holds`); and a seat with any pool unfed is given
  none. The model's cells put each pool in one draw set, so its `Free`,
  which asks room of all of `Covers`, and the code, which asks it of one
  model's pools, agree there.
- It has room (`room`) when some unmarked chained model of it would pass,
  for a worker job, the ceiling and pace line of every pool it draws, and
  that model's route would not refuse it (`Blocked`): an `api/` model
  asks `api_route.refusal`, the check foreman's `ApiRoute.refusal` makes.
- A launch names the turn that made it: foreman passes the turn's
  `DCFS_TURN_RESERVATION` as `--dispatching-turn`, and a launch that
  draws a chained pool that turn does not draw itself feeds every pool
  of the turn's seat (`launched`, `unfed`); a launch on the seat alone
  feeds nothing. The model has no launch on the turn's own pools: the
  seat is no pool of `WorkerPools`, and in no cell does a coordinator of
  `Feeders` have an `Own` pool, so `Launch` never draws one. The code's
  `Ledger.fed` does not feed on them, which
  `admission_test.test_a_launch_on_the_seat_alone_feeds_nothing` checks.
- A turn whose drainer is gone is given no exemption. The ledger drops
  the turn of a drainer seen gone (`Die`, `Prune`), so a drainer that
  dies before it completes frees its slot (`DeadTurnFreed`). A drainer's
  stat that is malformed or cannot be read is no answer, and check
  refuses, as for a reservation's holder; the model has no such answer.

## Variants

`Variant = "exempt"` is the design. Each other variant puts back one
mistake, and a known-bug config shows the property it breaks:

| Variant | Mistake | Breaks |
|---|---|---|
| `paced` | the code before F1263: the line refuses a dispatching turn while the worker pool idles and its quota perishes (Concierge, 2026-11-28 13:55 PST) | `DispatchAdmitted` |
| `anyTurn` | every turn over the line is exempt | `OthersPaced` |
| `unbounded` | the exempt turn passes the ceiling and the hold too | `CeilingKept` |
| `sharedSlot` | two turns are exempt for one free slot | `OneExemptPerIdleSlot` |
| `neverFeeds` | a coordinator stays exempt while it has a pool it never fed | `ExemptionFollowsDispatch` |
| `noPrune` | a dead drainer's turn holds its slot for good | `DeadTurnFreed` |
| `perPoolFed` | the code F1263 landed: bound 2 bars only the unfed pool, so a coordinator gets an exempt turn for every idle pool (the F1264 outage) | `ExemptionFollowsDispatch` |
| `perPool` | the code F1263 landed: an exempt turn holds its own pool's slot alone, so two turns are exempt for windows a job draws together (F1263's live sighting, ChatGPT Plus five-hour and week) | `OneExemptPerIdleSlot` |
| `routeBlind` | the code F1263 landed: a pool whose route refuses every job counts as idle (F1263's live sighting, the Anthropic API credit) | `ExemptOnlyDrawable` |
| `selfBlind` | a pool drawn with one the judged turn itself draws is judged free, though the turn takes that slot | `ExemptNotSelfDrawn` |

`perPool` and `routeBlind` run on `MC_admission_dispatch_pace_draws.cfg`'s
cell, with two pools drawn together and a refused one; `selfBlind` on
`MC_admission_dispatch_pace_selfdraw.cfg`'s; the others on
`MC_admission_dispatch_pace.cfg`'s. The selfdraw cell has the draws
cell's pools with none refused, and c2's own turn drawing w2, which a job
draws with w1, so w3 is the one pool c2 can be exempt for.
`known_bugs/admission_dispatch_pace_reach.cfg`,
`known_bugs/admission_dispatch_pace_reach_draws.cfg`,
`known_bugs/admission_dispatch_pace_reach_selfdraw.cfg` and
`known_bugs/admission_dispatch_pace_reach_self.cfg` are witnesses, not
bugs. Each cell reaches an exempt turn, so `DispatchAdmitted` through
`ExemptionFollowsDispatch` are not vacuous there. `ExemptOnlyDrawable` is
exercised only in the draws cell, the one with a refused pool.
`ExemptNotSelfDrawn` is exercised for a pool the turn itself draws in the
main cell, where c2's own turn draws w2 alone, and for a pool drawn with
one in the selfdraw cell; `reach_self` and `reach_selfdraw` show c2
exempt in each.

## Source map

| Model | Source in `tools/agents/` |
|---|---|
| `Line` | `admission.py`: `pace_line`, `pace_refusal` |
| `UnderCeiling`, `HeldFor` | `admission.py`: `budget_refusal`, `_headroom_decision`, `_chain_holds` |
| `Start`, exempt path | `admission.py`: `week_pace_exempt` with the job's `dispatch_pools` |
| `Eligible`, `Free`, `Fed`, `room`, `Covers`, `Own` | `admission.py`: `idle_worker_pools`, `co_drawn`; `Own` is the job's `draws` |
| `Blocked` | `api_route.py`: `refusal`; `admission.py`: `_judge_dispatch` |
| `turn` | `admission_reservations.py`: `Ledger.seat_turn`, the ledger's `turns` |
| `unfed`, `launched` | `admission_reservations.py`: `Ledger.fed`, `Ledger.unfed`, the ledger's `exemptions`; `admission.py`: `_record_dispatch` |
| `End` | `admission_reservations.py`: `Ledger.complete`, `Ledger.fail` |
| `Die`, `Prune` | `foreman_session.py`: `drain_held`; `admission_reservations.py`: `Ledger.release_dead` |
