# F1100: admission owns the waiting set

russ, 2026-11-18 (Main 665, `docs/plan/followups/F1100.tsv`): "If
admission correctly accounts, why have a held-launch queue at all?"
Main's answer: admission owns the waiting set. A refused job is recorded
in admission's ledger, not as a relaunch record, and on an event
admission decides over the whole set in one transaction. This note is
the model and the design; no code under `tools/agents/` changes in this
step.

## What exists today

Three queues hold refused work, each with its own retry:

- **Held launches.** A capacity refusal makes `tools/agents/foreman.py`
  exit 4 (`tools/agents/deferred_launch.py:EXIT_DEFERRED`) and leave a
  record: the argv to run again, the model-chain entries, the launcher's
  notify command, the reason. `tools/agents/deferred_launch.py:sweep`,
  run after each refresh by
  `tools/agents/dashboard_lanes.py:sweep_deferred_launches`, walks the
  records by class then age and starts at most one per quota bucket
  (`tools/agents/deferred_launch.py:_try`). The re-run asks admission
  again; a record just tried is left alone for
  `tools/agents/deferred_launch.py:CLAIM_SECONDS` (600 s), the time its
  admission may take, so that a second sweep does not start it twice.
- **Deferred coordinator turns.** A refused turn leaves its messages
  queued and writes `STATE.deferred`
  (`tools/agents/foreman_session.py:defer`);
  `tools/agents/dashboard_lanes.py:sweep_deferred` wakes each deferred
  coordinator after a reading, in the order of
  `tools/agents/dashboard_lanes.py:deferral_rank`, and each drainer asks
  admission again.
- **Held screens and idle pools.** `tools/agents/deferred_launch.py:idle_pools`
  tells a launcher when a pool its refused record waits for sits idle
  (F971).

None of the three is in admission's ledger
(`tools/agents/admission_reservations.py:Ledger`), so admission decides
each request alone: it does not know that a turn has waited on the pool
since yesterday when a new launch of the same coordinator asks (F1083),
and the sweep has to approximate "admitted but not yet charged" with a
claim that lasts a fixed time.

## The design

**The set.** An entry: owner, kind (`launch`, `turn`, `screen`), class
(its owner's, `tools/agents/priority_class.py`), cost bound, the pools
it charges, its claim (`none`, `deciding`, `duty`, `outage`, as
`formal/admission_combined.tla:Kinds`), its arrival. The set lives in the
reservation ledger, beside the reservations, so one
`tools/agents/admission_reservations.py:transaction` reads and writes
both.

**A request** (a launch's check, a drainer's turn, a screen) is one
ledger transaction: the entry joins the set and the set is decided. So
a refusal is recorded in the same transaction as the check that refused
it, and a request that would pass ahead of an entry waiting before it on
its pools does not pass.

**Decide.** On an event, one transaction walks the waiting entries by
class, then arrival:

1. An entry that is unblocked and that
   `formal/admission_combined.tla:Allowed` admits on every pool it
   charges, counting the reservations this walk has made, is reserved and
   leaves the set.
2. An entry that is not admitted blocks its pools for the rest of the
   walk (head of line per pool): a later entry that shares a pool with it
   waits, an entry on other pools goes on.
3. **Except an entry the spend alone refuses** (`Hopeless`): one that
   would be refused with nothing reserved and nothing running on its
   pools. No release in the window can let it in, so it blocks nothing.
   This is the one change from the brief's design, and the model is why
   (below).

The reservation is made before the start. An admitted job that has not
started yet already holds its charge and its slot, so the next walk
counts it: that is what `CLAIM_SECONDS` approximated, and why it goes.
A start that fails or crashes releases the reservation, as the ledger
releases any other (`formal/admission_reservation_release.tla`), and that
release is an event. Running work is never displaced.

**The events.** A request; a run's end (a slot frees); a meter reading
(a lag passes and held charges are released,
`tools/agents/admission_reservations.py:Ledger.reconcile`); a failed
start; a cancel. Never a timer.

**F1083 falls out of the order.** A coordinator's turn waits in its
coordinator's class, the class its launches inherit
(`tools/agents/deferred_launch.py:launcher_class` reads it from
`DCFS_COORDINATOR`). So a turn that waits on a pool comes before the
launches its coordinator asks for after it, and they wait behind it.
That needs the turn to be in the set: today a drainer's refused turn is
in none, and the new launch is admitted past it.

## The model

`formal/admission_waiting_set.tla`, a new module that instances
`formal/admission_combined.tla` once per pool and entry
(`admission_waiting_set.tla:P`), rather than a term of the combined
module:

- The combined model is one pool. Head of line *per pool*, and the
  `global` bug, need two pools and an entry that draws both; the combined
  module's state is a single pool's meter, held charges and slots.
- Its captured cells have 32,172 to 38,892 distinct states each with one
  turn per coordinator at a time
  (`docs/plan/notes/f1030-quota-duty/captures/admission_combined_test.log`,
  `docs/plan/notes/f1030-quota-duty/captures/admission_combined_over_test.log`);
  a set of four entries in arrival order on top of its time, holds and
  claims would not stay in the small class.
- The instance substitutes each pool's meter plus the charges the walk
  holds for the combined model's meter, and the entries holding a slot
  for its running turns, so the predicate is the combined model's
  `Allowed` itself, not a restatement: the ordinary path (concurrency,
  the screen rule, the target) and the exempt path (the pool's own limit,
  never below its target). Time, the chain holds and planning's
  preferred work are fixed at nothing; the combined model checks those
  terms, and this one checks the set's order.

`formal/admission_combined.tla` is unchanged, so its targets are too.

The walk is one ledger transaction. The model takes it one entry per
step (`WalkStep`) and lets no other action in until it ends, which is
the same as one atomic step.

**The cell** (`formal/MC_admission_waiting_set.tla`). Coordinator c1
(class 2) owns a turn t1 with a duty claim, a launch l1 and a screen s1;
c2 (class 1) owns a launch l2 that draws both pools. Pool pA is chained,
one slot, a target of 2 under a limit of 3; pB is a pool no chain draws
(the screen rule: one job), target and limit 2. Costs: l1 2, the others
1; spend: s1 0, the others 1. Any entry may ask at any time, in any
order, and be cancelled while it waits; any reserved entry may fail to
start.

| Property | Says |
|---|---|
| `NoOverAdmission` | on every pool, what admission has let in (decided, reserved or running) never passes the slots, the screen rule or the pool's own limit, never below its target (`formal/admission_combined.tla:ExemptCeiling`), counting the reading and the held charges; also between a decision and its start |
| `PriorityOrder` | no step admits an entry while an entry before it in the order (class, then arrival) that shares a pool with it, and that a release could serve, still waits |
| `OwnTurnFirst` | F1083: no step admits a coordinator's launch while that coordinator's turn, asked before it and sharing a pool, still waits |
| `ServedWhenFits` | with no event pending and no walk under way, every waiting entry is refused, or an entry before it on a pool it shares still waits: a walk would admit nothing more (Decide is maximal) |
| `EventuallyServed` | every waiting entry is admitted, cancelled, or refused by the spend alone; under weak fairness of the walk, readings, starts and ends, with no fairness for requests, failed starts or cancels |

The design's run:

```capture=docs/plan/notes/f1100-waiting-set/captures/admission_waiting_set_test.log
34233 states generated, 13055 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 23.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 6 and the 95th percentile is 3).
Finished in 35s at (2026-11-19 05:46:37)
tlc_test: TLC exited with status 0
tlc_test: PASS: no error found
```

## The known bugs

Each puts one mistake back (`formal/known_bugs/admission_waiting_set_*.cfg`)
and finds its counterexample:

| Variant | The mistake | Breaks | The counterexample |
|---|---|---|---|
| `skip` | a refused entry blocks nothing: any fitting entry passes | `PriorityOrder` | t1 holds pA's slot; l2 (class 1, pA and pB) is refused on pA; s1 (class 2) takes pB, the screen pool, ahead of it |
| `global` | a refused entry blocks every pool | `ServedWhenFits` | t1 holds pA's slot; l1 is refused on pA and blocks pB too; s1, on pB alone, waits though it fits |
| `startBeforeReserve` | a decision charges nothing until the job starts: the `CLAIM_SECONDS` world | `NoOverAdmission` | t1 is decided, not started; the next request's walk sees pA's slot free and lets l1 in too: two on one slot |
| `ownLaunchFirst` | a launch ranks before a turn of its class | `OwnTurnFirst` | t1 waits for pA's slot; l2 fails to start; l1, asked after t1, takes the slot |
| `hopelessBlocks` | the brief's strict head of line: an entry the spend alone refuses still blocks | `EventuallyServed` | l2's spend leaves pA at 1, so l1 (cost 2, target 2) can never fit; t1, the duty turn behind it, fits the limit (1 + 1 <= 3) and waits for ever |

These are the model's red: each failing run shows the property catching
the mistake it names.

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_skip_test.log
State 8: <WalkStep line 137, col 5 to line 144, col 45 of module admission_waiting_set>
/\ seq = 4
/\ meter = [pA |-> 0, pB |-> 0]
/\ pending = FALSE
/\ todo = <<>>
/\ status = [t1 |-> "reserved", l1 |-> "absent", l2 |-> "waiting", s1 |-> "reserved"]
/\ arr = [t1 |-> 1, l1 |-> 0, l2 |-> 2, s1 |-> 3]
/\ blk = {}
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_skip_test.log
tlc_test: PASS: found the expected violation: Action property PriorityOrder is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_global_test.log
State 8: <WalkStep line 137, col 5 to line 144, col 45 of module admission_waiting_set>
/\ seq = 4
/\ meter = [pA |-> 0, pB |-> 0]
/\ pending = FALSE
/\ todo = <<>>
/\ status = [t1 |-> "reserved", l1 |-> "waiting", l2 |-> "absent", s1 |-> "waiting"]
/\ arr = [t1 |-> 1, l1 |-> 2, l2 |-> 0, s1 |-> 3]
/\ blk = {}
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_global_test.log
tlc_test: PASS: found the expected violation: Invariant ServedWhenFits is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_start_before_reserve_test.log
State 5: <WalkStep line 137, col 5 to line 144, col 45 of module admission_waiting_set>
/\ seq = 3
/\ meter = [pA |-> 0, pB |-> 0]
/\ pending = FALSE
/\ todo = <<>>
/\ status = [t1 |-> "admitted", l1 |-> "admitted", l2 |-> "absent", s1 |-> "absent"]
/\ arr = [t1 |-> 1, l1 |-> 2, l2 |-> 0, s1 |-> 0]
/\ blk = {}
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_start_before_reserve_test.log
tlc_test: PASS: found the expected violation: Invariant NoOverAdmission is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_own_launch_first_test.log
State 8: <WalkStep line 137, col 5 to line 144, col 45 of module admission_waiting_set>
/\ seq = 4
/\ meter = [pA |-> 0, pB |-> 0]
/\ pending = FALSE
/\ todo = <<"t1">>
/\ status = [t1 |-> "waiting", l1 |-> "reserved", l2 |-> "done", s1 |-> "absent"]
/\ arr = [t1 |-> 2, l1 |-> 3, l2 |-> 1, s1 |-> 0]
/\ blk = {}
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_own_launch_first_test.log
tlc_test: PASS: found the expected violation: Action property OwnTurnFirst is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_blocks_test.log
State 14: <WalkStep line 137, col 5 to line 144, col 45 of module admission_waiting_set>
/\ seq = 5
/\ meter = [pA |-> 1, pB |-> 1]
/\ pending = FALSE
/\ todo = <<>>
/\ status = [t1 |-> "waiting", l1 |-> "waiting", l2 |-> "done", s1 |-> "done"]
/\ arr = [t1 |-> 4, l1 |-> 3, l2 |-> 2, s1 |-> 1]
/\ blk = {}

State 15: Stuttering
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_blocks_test.log
tlc_test: PASS: found the expected violation: Temporal properties were violated
```

A liveness counterexample needs the whole graph, about the design
cell's: at the `short` timeout the first run of this target timed out
with 401 distinct states found, so it, like the design's target, is
`moderate` in `formal/BUILD.bazel`.

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_blocks_test_short_timeout.log
//formal:known_bug_admission_waiting_set_hopeless_blocks_test           TIMEOUT in 60.3s
```

## What the model rejected

- **Strict head of line** (the brief's design, `hopelessBlocks`). An
  entry that cannot fit until the window resets holds its pools until
  the reset. Behind it can be a duty's turn, whose guarantee
  (`formal/admission_combined.tla:DutyEventuallyAdmitted`: admitted unless
  the spend leaves no room under the limit) the set would then break.
  With the exception, an entry that a release could serve still holds
  its pools, so `PriorityOrder` holds for every entry the order can
  help.
- **Skip** (any fitting entry passes). Starves a large entry behind a
  stream of small ones, and lets a lower class take a pool a higher one
  needs (`skip`).
- **One refusal blocks everything** (`global`). A launch waiting for one
  pool's slot would hold a screen on a pool it does not draw.
- **Decide, then charge at the start** (`startBeforeReserve`). Today's
  re-run checks admission again at its start, so production refuses
  rather than over-admits; the price is the 600 s claim and the repeated
  refusals F974 recorded (`docs/plan/followups/F974.tsv`, Main 451: one
  head refused and tried again 24 times in a row). Once the decision
  is the only check, a decision that does not charge over-admits.
- **Launches before turns** (`ownLaunchFirst`). F1083 as it happened:
  the workers spent the pool while the turn that reviews their work
  waited.

Not modeled, and what each would add:

- **Time.** The pace line and the ramp move with time
  (`tools/agents/admission.py:pace_line`,
  `tools/agents/admission.py:pool_target`), so "the spend alone refuses
  it" is a judgement at one reading: an entry the pace line refuses now
  may fit at a later reading, and the later entries that pass it
  meanwhile spend room it would have had. The model, with no time,
  cannot say how much; open question 2.
- **Chain holds and planning's preferred work.** They are terms of
  `Allowed`; the combined model checks them. In the set they would be
  more refusals of the same shape.
- **A window's reset.** The model is one window, as the combined and
  release models are; a reset is a reading that releases everything.

## What deferred_launch.py becomes

**Goes:**

- The records (`tools/agents/deferred_launch.py:defer`,
  `tools/agents/deferred_launch.py:update_reason`, the files under
  `~/.cache/dcfs/deferred-launches`): a refused launch is an entry of the
  set in the reservation ledger.
- The one start per bucket (`tools/agents/deferred_launch.py:_try`'s
  `started`): the walk counts the reservations it has made, so it can
  admit as many as fit.
- `CLAIM_SECONDS`, `tried_at` and `tried_state`, and the rotation of
  records refused with an unchanged view: an admitted entry is reserved
  in the decision's transaction, so it cannot be started twice and is
  never re-asked; a refused one is asked again only by an event.
- `STATE.deferred` as a separate queue: a drainer's refused turn is an
  entry of kind `turn`, and
  `tools/agents/dashboard_lanes.py:sweep_deferred`'s wake-up of every
  deferred coordinator becomes the starter's start of the admitted ones.

**Stays:**

- A starter of admitted entries: `sweep` becomes "run Decide, then
  start each entry the decision reserved" (a launch's argv, with its
  reservation id; a turn's drainer; a screen). A start that fails
  releases the reservation, which is the next event.
- `list` and `cancel`, as views of the set: `list` reads the waiting
  entries in order with the reason each is refused or blocked (and by
  which entry); `cancel ID` removes an entry, which is an event.
- `idle_pools` (F971), reading the set instead of the records.
- `launcher_class` and the notify command, as fields of the entry.

**foreman.py's exit 4** then means "your job is in admission's waiting
set as entry ID; it starts when a decision admits it, and you are told
through the notify command". The launcher's handling is unchanged.
Exit 2 stays a refusal for good (a check that gives no answer).

**Which events run Decide:**

- the refresh unit's meter reading
  (`tools/agents/dashboard_lanes.py:sweep_deferred`, the refresh unit's
  ExecStartPost), which releases the charges whose lag has passed;
- a run's end, which row F1029 is adding to the sweep;
- a refusal: the request itself, in its own transaction;
- a cancel, and a failed start.

A request decides the whole set, not only itself, so an entry can be
admitted at another job's request; the starter starts it.

**How F971's planning reads the set.** Planning needs the demand on each
pool: today it assembles that from the inboxes
(`tools/agents/admission_policy.py:queued_turns`) and the deferred
records (`tools/agents/admission_policy.py:blocked_launches`, which skips
records a sweep has claimed for `CLAIM_SECONDS`). With the set, the
demand is the waiting entries on the pool, in the order they will be
served, each with its cost bound and class; held work (an entry blocked
by a model mark until a time) is an entry whose `not_before` is part of
the refusal. `formal/admission_quota_planning.tla:PreferredFunded` then
reads its preferred work from the set rather than from two sources.

## Open questions for Main

1. **The hopeless exception.** The model argues for it: strict head of
   line holds a duty's turn behind an entry that cannot fit until the
   reset. Does Main take it, or keep strict head of line and exempt
   duty and outage claims from blocking instead?
2. **Time and "the spend alone refuses it".** With pacing, an entry the
   pace line refuses now may fit later; later entries pass it until
   then. Judge "hopeless" against the pool's target only (pacing
   refusals block), or against the whole predicate at the reading (as
   modeled)?
3. **Where a waiting turn's messages live.** The entry is in the ledger;
   the messages stay in the coordinator's inbox. Does the drainer, on a
   new message, add to its waiting entry (keeping its arrival), or
   replace it?
4. **Class of a coordinator's turn.** `OwnTurnFirst` needs the turn in
   its coordinator's class. `tools/agents/foreman_session.py:admission_refusal`
   asks `--priority 3 --coordinator NAME`, and admission takes the class
   from the name. Confirm that this is always the class its launches
   inherit, including for a coordinator missing from the class table.
5. **Order of the work.** The model and this note first; then, test
   first, the set in the ledger and Decide in `tools/agents/admission.py`;
   then `deferred_launch.py` reduced to the starter and its views; then
   the drainer's turns and screens moved in. One land each?
