# Effort: failure-detection (foreman: Toueg, foreman-22; sub-foreman of Hopper)

An index of links, not copies: each rule is homed once in `docs/rules/`.
The brief is [brief.md](brief.md), the restart point; refresh it at
milestones.

## Slices

| Slice | What it does | State | Row |
|---|---|---|---|
| FD0 | Survey: list each way a foreman stops making progress, with the event that shows it and where that event is visible (drainer, turn lifecycle, run records). | queued | F628 |
| FD1 | Permission denials become events: the drainer records a denial as a structured event with the foreman, the command and the owner who can remove it. | queued | F628 |
| FD2 | A turn that ends with work open (no run in flight, no stated blocker, a queue not empty) is a defined state the turn lifecycle reports. | queued | F628 |
| FD3 | Delivery faults (queued and never delivered, read and never cleared) are events, with the model first. Agree the boundary with Corbato first. | queued | F534 |
| FD4 | Results with no recipient (a run finished, a MERGE verdict) wake the foreman that must act: the detection half beside F520 stage 2. | queued | F520 |
| FD5 | The signal interface to Lamport: an event with the reason and the owner, replacing the periodic stall test. | queued | F548 |
| FD6 | The liveness scan (`tools/agents/liveness_scan.py`, P1 to P7): after every send and turn end it finds a held wakeup, a stale drainer, undelivered or unread mail, a denial, a quiet gate wait and a claimed run that is not running; confirms at the second sighting; reports once per finding to its owner. | merged (859933148 to 5541bb78b) | F628 |
| FD7 | The [waits-for note](/docs/plan/notes/liveness-waits-for-2026-11-07.md): P1 to P7 as one check (six collapse; P2 does not); recommends keeping the predicates and a machine-readable `Waiting-on` line for untraceable waits. | merged (9d829627a) | F628 |
| FD8 | The deferred stall in the scan: a deferred coordinator is not a stall; `deferred_stalled.json` ("reader failed, N deferred") is reported to Main. Waits on Erlang's admission branch. | queued | F750 |
| FD9 | The struggle tool (`tools/agents/struggle.py`): tells a worker that struggles (repeat crashes, pool draw share) from one that works. The digest section is on branch `delegate-struggle-author`, not yet reviewed; `pool_draws.py` is on main, so outline (d) can use it; outline (b) needs the run-record format. | queued | F628 |

## Scope

russ, 2026-11-07: "Liveness is clearly not working for Corbato. Fix it and
find a better way to know that an agent isn't working correctly than waiting
many hours, guessing, and killing it." Event-driven, no timers in checked-in
code, model first for concurrency, a stall a defined state.

## Rules that bear on it

- Messages to Main and to other foremen: `docs/rules/index-foreman.md`
  (escalate only; the inbox between foremen).
- [Slice table](/docs/rules/process/slice-table.md)
- [Stop on denial](/docs/rules/process/stop-on-denial.md)
- Process index: `docs/rules/index-process.md`

## Boundaries

Corbato (foreman-18) keeps the inbox and drainer plumbing and F534; Lamport
(foreman-11) consumes the signals and acts on them. Both interfaces are to
be agreed (FD3, FD5).

## Waiting on

Erlang's admission branch (FD8) and the run-record format (FD9, outline (b)).
FD0 to FD5 stay queued.
