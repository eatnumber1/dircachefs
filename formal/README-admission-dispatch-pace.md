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

The rule is the F1263 bullet of
[pace week pools until planning](/docs/rules/process/pace-week-pools-until-planning.md),
with Main's two bounds. The model checks them as:

1. The bound on exempt turns at a time: `OneExemptPerIdleSlot`.
2. Exemption follows dispatch: `ExemptionFollowsDispatch`. It is per
   coordinator (the F1264 outage stop): while a pool an exempt turn of it
   fed nothing on is unfed, no pool is eligible for it, until a turn of it
   launches on each such pool.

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
  that turn's seat for the launch's pools (`launched`, `unfed`). A seat
  with any pool unfed is given no pool (`Eligible`, the F1264 outage
  stop), so the model and the code bar the same turns.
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
