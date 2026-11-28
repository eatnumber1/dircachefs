# The dispatch pace model

`admission_dispatch_pace.tla` models the Claude week's pace line beside the
turns that route work to idle worker pools (F1263). One seat pool, the
Claude week, pays every coordinator's turns. A coordinator's turn routes
worker jobs to the pools of `WorkerPools`; `Feeders` are the coordinators
whose work routes there at all. The seat has a ceiling (`Target`) and a
pace line (`Line`). `Holder`'s chain holds `Hold` points of the seat for
its dependent jobs: every other turn counts them under the ceiling, and the
holder may spend them.

## The rule

russ, 2026-11-28, chose the option "Exempt dispatching turns" (row F1263).
The option's description, which is Main's wording and not russ's: a
coordinator turn passes the week-pool pace line while one of its workers'
pools sits idle with fit work queued; the ceiling still applies. Main
bounded it the same day (row F1263), since nearly every coordinator's
chains draw some pool that idles, and an exemption for any such turn is
an exemption for every turn:

1. An exempt turn takes, while it runs, the slot of the idle pool it is
   exempt for, so a second turn is not exempt for the same slot
   (`OneExemptPerIdleSlot`).
2. A coordinator whose last exempt turn for a pool launched no job there
   is not exempt for that pool again until a turn of it does launch there
   (`ExemptionFollowsDispatch`). Its ordinary paced turns still run
   whenever the week is under its line, so it is never shut out for good.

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
- It has room (`room`) when some unmarked chained model of it would pass,
  for a worker job, the ceiling and pace line of every pool it draws.
- A launch names the turn that made it: foreman passes the turn's
  `DCFS_TURN_RESERVATION` as `--dispatching-turn`, and the launch feeds
  that turn's seat for the launch's pools (`launched`, `unfed`).
- A turn whose drainer cannot be read is given no exemption. The ledger
  drops the turn of a drainer seen gone or unreadable (`Die`, `Prune`), so
  a drainer that dies before it completes frees its slot
  (`DeadTurnFreed`).

## Variants

`Variant = "exempt"` is the design. Each other variant puts back one
mistake, and a known-bug config shows the property it breaks:

| Variant | Mistake | Breaks |
|---|---|---|
| `paced` | the code before F1263: the line refuses a dispatching turn while the worker pool idles and its quota perishes (Concierge, 2026-11-28 13:55 PST) | `DispatchAdmitted` |
| `anyTurn` | every turn over the line is exempt | `OthersPaced` |
| `unbounded` | the exempt turn passes the ceiling and the hold too | `CeilingKept` |
| `sharedSlot` | two turns are exempt for one free slot | `OneExemptPerIdleSlot` |
| `neverFeeds` | a coordinator stays exempt for a pool it never feeds | `ExemptionFollowsDispatch` |
| `noPrune` | a dead drainer's turn holds its slot for good | `DeadTurnFreed` |

`known_bugs/admission_dispatch_pace_reach.cfg` is a witness, not a bug: the
design reaches an exempt turn, so the invariants are not vacuous.

## Source map

| Model | Source in `tools/agents/` |
|---|---|
| `Line` | `admission.py`: `pace_line`, `pace_refusal` |
| `UnderCeiling`, `HeldFor` | `admission.py`: `budget_refusal`, `_headroom_decision`, `_chain_holds` |
| `Start`, exempt path | `admission.py`: `week_pace_exempt` with the job's `dispatch_pools` |
| `Eligible`, `Free`, `room` | `admission.py`: `idle_worker_pools` |
| `turn` | `admission_reservations.py`: `Ledger.seat_turn`, the ledger's `turns` |
| `unfed`, `launched` | `admission_reservations.py`: `Ledger.fed`, `Ledger.unfed`, the ledger's `exemptions`; `admission.py`: `_record_dispatch` |
| `End` | `admission_reservations.py`: `Ledger.complete`, `Ledger.fail` |
| `Die`, `Prune` | `foreman_session.py`: `drain_held`; `admission_reservations.py`: `Ledger.release_dead` |
