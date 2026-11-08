# The liveness scan as a waits-for check

Status: a design note for Main, written before any code change (Main,
2026-11-07 18:55 PST: "see whether P1-P7 collapse into that one check, and
say so in your next design note. No rebuild before Main sees it").
The scan is in `tools/agents/liveness_scan.py`; its predicates are in
`docs/plan/notes/liveness-scan-2026-11-07.md`.

## The framing

Every stall so far was a wait on an event nobody will produce. Model each
waiting agent as a node with at most one outgoing edge, "I wait for E, which
P produces". A stall is then one of three shapes, all knowable without a
timer:

1. **Absent producer**: P is dead, was never started, or was never told.
2. **Cycle**: P is itself (transitively) waiting for the waiter.
3. **Lost event**: P is alive and idle, and E was produced but not
   delivered. Nothing waits on P, so this is the one shape that is not a
   wait; it needs the wait to carry the delivery state (see P1).

## How P1-P7 map

- **P1 held**: waits: the CLI waits for the next message; the drainer waits
  for the CLI to exit after its result. Producer: drainer and CLI, each of the
  other. Shape: a 2-cycle (F534's stuck wakeup).
- **P2 stale**: waits: nothing. Producer: the drainer itself, which
  delivers but runs old code. Shape: not a wait: no edge to resolve.
- **P3 undelivered**: waits: a message waits for a drainer. Producer: a
  drainer. Shape: absent producer.
- **P4 denied**: waits: the foreman waits for an approval. Producer: the
  person who can grant it, never told. Shape: absent (unaware) producer.
- **P5 unread, interactive**: waits: a message waits for a reader. Producer:
  whoever sits in the session. Shape: producer possibly absent.
- **P6 gate wait**: waits: a worker waits for a lock. Producer: the holder.
  Shape: a wait on a live producer; a stall only if the holder is dead or
  itself waiting.
- **P7 claimed run**: waits: the foreman waits for a run's completion.
  Producer: the run's process. Shape: absent producer.
- **deferred (planned, not built)**: Main's message of 2026-11-07 21:00
  PST says Erlang's branch `quota-drainer-admission` (lane-29) adds a
  coordinator state `STATE.deferred` and a file `deferred_stalled.json`
  for a failed Claude meter read. Nothing in the repository defines them
  yet; the scan does not read them. As a wait: a coordinator waits for a
  meter reading, produced by the meter read; absent producer when the
  stalled file exists.

Answer: **six of seven collapse** (P1, P3, P4, P5, P6, P7), and so does
the planned deferred state. **P2 does not**: a stale drainer waits for nothing;
it is a defect of the producer (an old copy of the code), so it stays a
state predicate beside the graph check.

The collapse also sharpens P6. Today every gate wait is reported; as an edge
it is a stall only when the holder is dead (cannot happen with a flock) or
the holder is itself a waiter in a chain that ends in an absent producer or a
cycle. Most gate waits are normal and would stop being reported.

## What the collapse costs

The scan today *infers* each edge from files and processes, one predicate per
kind of edge. A single check needs the edge to exist for every wait, and some
waits leave no file or process: Liskov waiting for an approval, a foreman
waiting on a person. The inference for those is P7's regex over the last
result, which is a guess.

The repository already has the declaration. The effort indexes
(`docs/plan/efforts/tooling/AGENTS.md:37`, `observability/AGENTS.md:46`,
and the others) say, from Main's ruling of 2026-11-01, that a turn ends only
when (a) a run is in flight, (b) one line says what blocks the agent, or (c)
the queue is empty. Make (b) machine-readable: the last result ends with
`Waiting-on: KIND TARGET`, where KIND is one of:

- `run PATH`: a run whose completion is delivered by a process with that
  lane or pid;
- `agent NAME`: another foreman or session, which must have the message in
  its inbox;
- `person NAME`: russ or Main, who must have been sent a message the scan can
  see in an inbox;
- `gate`: a Bazel gate admission.

The check then needs no regex: it reads the line, resolves the producer, and
tests it:

- `run`: a live process in the lane, or a child of the CLI;
- `agent`: the message is in the target's inbox and the target is not itself
  stalled (the cycle test follows its `Waiting-on`);
- `person`: the message is in the person's inbox (a P5 for interactive
  sessions already reads this);
- no `Waiting-on` line and no (a) or (c): a finding (a turn ended idle).

## Decision for Main

Two ways to go, neither built yet:

1. **Keep P1-P7** and add `Waiting-on` only for the waits that leave no
   trace (a person, an approval). Smallest change; the graph exists only as
   a P7 generalization plus a cycle test over `agent` edges.
2. **One graph check** that replaces P1, P3, P4, P5, P6 and P7 with edge
   resolution (P2 and the deferred files stay as state predicates). One
   mechanism to model in TLA+ (the ledger and dedup are unchanged), but
   every agent must write the line, and a foreman that does not is a finding
   itself.

Recommendation: option 1 now. Option 2's gain (one rule) is real, but its
cost is a convention change across every foreman prompt, and P1-P5 already
work off facts nobody can forget to declare. Take option 2 only if the
`Waiting-on` line proves reliable in P7.

The model in `formal/liveness_scan.tla` covers the dedup and the lock
ordering, not the predicates, so neither option changes it.
