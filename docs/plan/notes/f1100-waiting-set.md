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
(its owner's, below), cost bound, the pools it charges, its claim
(`none`, `deciding`, `duty`, `outage`, as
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
3. **Except a hopeless entry** (Main, 2026-11-19): one that cannot fit
   even on the line at the pool's reset, under the whole predicate, with
   nothing reserved and nothing running on its pools. No release before
   the reset lets it in, so it blocks nothing: capacity is not held idle
   behind work that cannot use it (work conservation, russ's
   one-perishable-pool model). It keeps its place: it is not refused for
   good and its arrival does not change, so at the reset, where it fits,
   it runs before every entry after it on its pools. Passing never
   starves it (`formal/admission_waiting_set.tla:PassedServedAtReset`,
   `formal/admission_waiting_set.tla:PriorityOrder`).

**Hopeless, made precise.** The pace line rises to the pool's target by
the reset (`tools/agents/admission.py:pace_line`, the target by the share
of the window gone), and the target term already bounds the ordinary
path, so at the reset the pace line refuses nothing the target admits. A
pacing refusal alone therefore never makes an entry hopeless: an entry
the pace line alone refuses only waits, and it blocks the later entries
on its pools (`formal/admission_waiting_set.tla:PacedNeverHopeless`,
`formal/admission_waiting_set.tla:PacedBlocks`). Judging "hopeless" on
this reading's pace line instead would let later entries take, while the
line rises, the room it waits for (`hopelessNow`, below).

The reservation is made before the start. An admitted job that has not
started yet already holds its charge and its slot, so the next walk
counts it: that is what `CLAIM_SECONDS` approximated, and why it goes.
A start that fails or crashes releases the reservation, as the ledger
releases any other (`formal/admission_reservation_release.tla`), and that
release is an event. Running work is never displaced.

**The events.** A request; a run's end (a slot frees); a meter reading
(a lag passes and held charges are released,
`tools/agents/admission_reservations.py:Ledger.reconcile`, and the pace
line has risen); the pool's reset; a failed start; a cancel. Never a
timer.

**A message to a waiting turn** (Main, 2026-11-19). The entry is in the
ledger; the messages stay in the coordinator's inbox. A new message to a
coordinator whose turn waits adds to that entry (its cost bound and its
claims become the batch's) and keeps the entry's arrival. Replacing the
entry would give a busy coordinator a new arrival on every message, and
a coordinator that is sent messages faster than the pool frees would
never reach the head of its class.

**A coordinator's class** (Main, 2026-11-19: established from the code,
not assumed). A turn and its workers' launches get one class, the class
table's (`tools/agents/config/priority_classes.toml`) or, for a
coordinator in no list, the one default
`tools/agents/priority_class.py:UNKNOWN_CLASS` (3):

- The drainer asks admission with `--priority 3 --coordinator NAME`
  (`tools/agents/foreman_session.py:admission_refusal`), NAME from
  `tools/agents/foreman_session.py:turn_coordinator`: its own roster name
  (`unknown` with none), or a deciding sender's of a better class. The
  runs the turn starts get that NAME as `DCFS_COORDINATOR`
  (`tools/agents/foreman_session.py:run_batch`).
- A launch asks with `--coordinator`, that `DCFS_COORDINATOR`
  (`tools/agents/foreman.py:admission_refusal`), at its launcher's own
  `--priority`.
- `tools/agents/admission.py:_check` looks the name up with
  `tools/agents/priority_class.py:class_of`: the table's class, or
  `UNKNOWN_CLASS` for a name in no list. The rank
  (`tools/agents/admission_policy.py:inherited`) is the class before the
  `--priority`, so the turn's 3 and the launch's own priority do not
  part them.
- A held launch's record is ordered by
  `tools/agents/deferred_launch.py:launcher_class`, which reads
  `DCFS_COORDINATOR` through the same `class_of`.

So the code agrees, and
`tools/agents/admission_test.py:test_a_coordinator_in_no_list_runs_turns_and_launches_as_one`
pins it: it passed on main's `tools/agents/` with no change. It calls
both `admission_refusal` functions with the runner faked, for a session
file the roster does not name, and reads `--coordinator` from the argv
each builds: the turn's, a launch's given `DCFS_COORDINATOR` as
`run_batch` sets it, and a launch's without it. All three give the same
name, which `class_of` puts in `UNKNOWN_CLASS`, as does
`launcher_class`. The test sets the launch's environment as `run_batch`
does; it does not run `run_batch`.

```capture=docs/plan/notes/f1100-waiting-set/captures/admission_test.log
Ran 187 tests in 3.103s

OK

Executed 1 out of 1 test: 1 test passes.
```

One ordering outside admission differs:
`tools/agents/dashboard_lanes.py:deferral_rank` wakes deferred
coordinators by their own class
(`tools/agents/priority_class.py:state_class`), not the class a turn
inherited from a deciding sender. For a coordinator in no list both are
3; the set, which orders entries by the class the request carried,
retires that sweep (below).

**F1083 falls out of the order.** A coordinator's turn waits in its
coordinator's class, the class its launches inherit (above). So a turn
that waits on a pool comes before the launches its coordinator asks for
after it, and they wait behind it. That needs the turn to be in the set:
today a drainer's refused turn is in none, and the new launch is admitted
past it.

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
  a set of four entries in arrival order on top of its holds and claims
  would not stay in the small class.
- The instance substitutes each pool's meter plus the charges the walk
  holds for the combined model's meter, the entries holding a slot for
  its running turns, and the waiting set's time for its tick, so the
  predicate is the combined model's `Allowed` itself, not a restatement:
  the ordinary path (concurrency, the screen rule, the target, the pace
  line on a chained pool) and the exempt path (the pool's own limit,
  never below its target). The ramp, the reserve, the chain holds and
  planning's preferred work are fixed at nothing; the combined model
  checks those terms, and this one checks the set's order.
- Time is `WindowTicks` ticks of a window and `Windows` windows. A tick
  is the refresh unit's reading at a later time (the pace line has
  risen: an event). `Reset`, at the window's end, zeroes the meter and
  releases the ended runs' charges; reserved and running entries keep
  theirs into the new window.
- `Hopeless` is `Allowed` refused at tick `WindowTicks`, the reset's
  line, with nothing reserved or running: Main's definition. The model
  has no message event; an entry's arrival never changes, which is what
  "add, keeping its arrival" asks.
- An entry's class is its owner's in `ClassTable`, or `DefaultClass` for
  an owner in no list.

`formal/admission_combined.tla` is unchanged, so its targets are too.

The walk is one ledger transaction. The model takes it one entry per
step (`WalkStep`) and lets no other action in until it ends, which is
the same as one atomic step.

**The cell** (`formal/MC_admission_waiting_set.tla`). Coordinator c1, in
no list of the class table (the default, 3), owns a turn t1 with a duty
claim, a launch l1 and a screen s1; c2 (class 1) owns a launch l2 that
draws both pools. The turn asks with the drainer's priority 3, the
others with 1. Pool pA is chained, one slot, a target of 2 under a limit
of 3; pB is a pool no chain draws (the screen rule: one job), target and
limit 2. Two windows of two ticks: pA's pace line is 0, 1 and 2. Costs:
l1 2, the others 1; spend: s1 0, the others 1. Any entry may ask at any
time, in any order, and be cancelled while it waits; any reserved entry
may fail to start.

| Property | Says |
|---|---|
| `NoOverAdmission` | on every pool, what admission has let in (decided, reserved or running) never passes the slots, the screen rule or the pool's own limit, never below its target (`formal/admission_combined.tla:ExemptCeiling`), counting the reading and the held charges; also between a decision and its start |
| `PriorityOrder` | no step admits an entry while an entry before it in the order (class, then arrival) that shares a pool with it, and that is not hopeless, still waits |
| `OwnTurnFirst` | F1083: no step admits a coordinator's launch while that coordinator's turn, asked before it and sharing a pool, still waits |
| `ServedWhenFits` | with no event pending and no walk under way, every waiting entry is refused, or an entry before it on a pool it shares still waits: a walk would admit nothing more (Decide is maximal) |
| `EventuallyServed` | every waiting entry is admitted, cancelled, or hopeless; under weak fairness of the walk, readings, time, the reset, starts and ends, with no fairness for requests, failed starts or cancels |
| `PassedServedAtReset` | answer 1: a hopeless entry waiting before the model's last window is admitted or cancelled, unless it is hopeless again in the last window; it is never refused for good |
| `PacedNeverHopeless` | answer 2: an entry the pace line alone refuses (admitted with pacing off) is never hopeless to the walk |
| `PacedBlocks` | answer 2: such an entry, reached unblocked by the walk, blocks its pools for the rest of the walk |
| `OneClassPerOwner` | answer 4: every job of one owner that has asked, turn or launch, is in one class |

Why `PacedNeverHopeless` holds: an entry admitted with pacing off in
the present state is admitted with pacing off with nothing reserved or
running (fewer charges and slots), and at the reset's tick the pace term
is the target term; so it is admitted on the reset's line, and is not
hopeless.

The design's run:

```capture=docs/plan/notes/f1100-waiting-set/captures/admission_waiting_set_test.log
244336 states generated, 76352 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 31.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 7 and the 95th percentile is 3).
Finished in 06min 14s at (2026-11-20 04:59:25)
tlc_test: TLC exited with status 0
tlc_test: PASS: no error found
```

## The known bugs

Each puts one mistake back (`formal/known_bugs/admission_waiting_set_*.cfg`)
and finds its counterexample:

| Variant | The mistake | Breaks | The counterexample |
|---|---|---|---|
| `skip` | a refused entry blocks nothing: any fitting entry passes | `PriorityOrder` | at tick 0 the pace line holds l1 on pA; t1, c1's duty turn asked after it, passes it on pA |
| `global` | a refused entry blocks every pool | `ServedWhenFits` | l1, held by the pace line on pA, blocks pB too; s1, on pB alone, waits though it fits |
| `startBeforeReserve` | a decision charges nothing until the job starts: the `CLAIM_SECONDS` world | `NoOverAdmission` | t1 is decided, not started; the next request's walk sees pA's slot free and lets l2 in too: two on one slot |
| `ownLaunchFirst` | a launch ranks before a turn of its class | `OwnTurnFirst` | t1 waits for pA's slot; l2 fails to start; l1, asked after t1, takes the slot |
| `hopelessBlocks` | the brief's strict head of line: a hopeless entry still blocks | `EventuallyServed` | in the second window l2's spend leaves pA at 1, so l1 (cost 2, target 2) cannot fit; t1, the duty turn behind it, fits the limit (1 + 1 <= 3) and waits for ever |
| `dropHopeless` | a hopeless entry is refused for good, out of the set | `PassedServedAtReset` | t1's spend leaves pA at 1 and l1 is dropped; the reset frees pA and l1 is never served |
| `hopelessNow` | hopeless judged on this reading's pace line, not the reset's | `PacedNeverHopeless` | l1 asks at tick 0, where pA's pace line is 0; it fits on the reset's line, and the walk calls it hopeless |
| `unclassed` | a coordinator in no list has no class: each job ranks by its own priority | `OneClassPerOwner` | t1 ranks 3 (the drainer's priority), l1 1 |

These are the model's red: each failing run shows the property catching
the mistake it names.

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_skip_test.log
State 6: <WalkStep line 170, col 5 to line 180, col 59 of module admission_waiting_set>
/\ seq = 3
/\ window = 1
/\ meter = [pA |-> 0, pB |-> 0]
/\ pending = FALSE
/\ tick = 0
/\ todo = <<>>
/\ status = [t1 |-> "reserved", l1 |-> "waiting", l2 |-> "absent", s1 |-> "absent"]
/\ arr = [t1 |-> 2, l1 |-> 1, l2 |-> 0, s1 |-> 0]
/\ blk = {}
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_skip_test.log
tlc_test: PASS: found the expected violation: Action property PriorityOrder is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_global_test.log
State 6: <WalkStep line 170, col 5 to line 180, col 59 of module admission_waiting_set>
/\ seq = 3
/\ window = 1
/\ meter = [pA |-> 0, pB |-> 0]
/\ pending = FALSE
/\ tick = 0
/\ todo = <<>>
/\ status = [t1 |-> "absent", l1 |-> "waiting", l2 |-> "absent", s1 |-> "waiting"]
/\ arr = [t1 |-> 0, l1 |-> 1, l2 |-> 0, s1 |-> 2]
/\ blk = {}
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_global_test.log
tlc_test: PASS: found the expected violation: Invariant ServedWhenFits is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_start_before_reserve_test.log
State 6: <WalkStep line 170, col 5 to line 180, col 59 of module admission_waiting_set>
/\ seq = 3
/\ window = 1
/\ meter = [pA |-> 0, pB |-> 0]
/\ pending = FALSE
/\ tick = 1
/\ todo = <<>>
/\ status = [t1 |-> "admitted", l1 |-> "absent", l2 |-> "admitted", s1 |-> "absent"]
/\ arr = [t1 |-> 1, l1 |-> 0, l2 |-> 2, s1 |-> 0]
/\ blk = {}
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_start_before_reserve_test.log
tlc_test: PASS: found the expected violation: Invariant NoOverAdmission is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_own_launch_first_test.log
State 10: <WalkStep line 170, col 5 to line 180, col 59 of module admission_waiting_set>
/\ seq = 4
/\ window = 1
/\ meter = [pA |-> 0, pB |-> 0]
/\ pending = FALSE
/\ tick = 2
/\ todo = <<"t1">>
/\ status = [t1 |-> "waiting", l1 |-> "reserved", l2 |-> "done", s1 |-> "absent"]
/\ arr = [t1 |-> 2, l1 |-> 3, l2 |-> 1, s1 |-> 0]
/\ blk = {}
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_own_launch_first_test.log
tlc_test: PASS: found the expected violation: Action property OwnTurnFirst is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_blocks_test.log
State 16: <WalkStep line 170, col 5 to line 180, col 59 of module admission_waiting_set>
/\ seq = 4
/\ window = 2
/\ meter = [pA |-> 1, pB |-> 1]
/\ pending = FALSE
/\ tick = 2
/\ todo = <<>>
/\ status = [t1 |-> "waiting", l1 |-> "waiting", l2 |-> "done", s1 |-> "absent"]
/\ arr = [t1 |-> 3, l1 |-> 2, l2 |-> 1, s1 |-> 0]
/\ blk = {}

State 17: Stuttering
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_blocks_test.log
tlc_test: PASS: found the expected violation: Temporal properties were violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_drop_hopeless_test.log
State 11: <Reset line 224, col 5 to line 230, col 40 of module admission_waiting_set>
/\ seq = 3
/\ window = 2
/\ meter = [pA |-> 0, pB |-> 0]
/\ pending = TRUE
/\ tick = 0
/\ todo = <<>>
/\ status = [t1 |-> "done", l1 |-> "refused", l2 |-> "absent", s1 |-> "absent"]
/\ arr = [t1 |-> 1, l1 |-> 2, l2 |-> 0, s1 |-> 0]
/\ blk = {}
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_drop_hopeless_test.log
tlc_test: PASS: found the expected violation: Temporal properties were violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_now_test.log
State 2: <Request line 154, col 5 to line 159, col 40 of module admission_waiting_set>
/\ seq = 2
/\ window = 1
/\ meter = [pA |-> 0, pB |-> 0]
/\ pending = FALSE
/\ tick = 0
/\ todo = <<"l1">>
/\ status = [t1 |-> "absent", l1 |-> "waiting", l2 |-> "absent", s1 |-> "absent"]
/\ arr = [t1 |-> 0, l1 |-> 1, l2 |-> 0, s1 |-> 0]
/\ blk = {}
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_now_test.log
tlc_test: PASS: found the expected violation: Invariant PacedNeverHopeless is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_unclassed_test.log
State 4: <Request line 154, col 5 to line 159, col 40 of module admission_waiting_set>
/\ seq = 3
/\ window = 1
/\ meter = [pA |-> 0, pB |-> 0]
/\ pending = FALSE
/\ tick = 0
/\ todo = <<"l1">>
/\ status = [t1 |-> "reserved", l1 |-> "waiting", l2 |-> "absent", s1 |-> "absent"]
/\ arr = [t1 |-> 1, l1 |-> 2, l2 |-> 0, s1 |-> 0]
/\ blk = {}
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_unclassed_test.log
tlc_test: PASS: found the expected violation: Invariant OneClassPerOwner is violated
```

A liveness counterexample needs much of the graph: before the pace
line and the reset were modeled, `hopelessBlocks`' target timed out at
the `short` timeout with 401 distinct states found. Now `hopelessBlocks`
and `dropHopeless` take about a minute each and are `medium` and
`moderate`; the design's cell, 76,352 distinct states in 6 min 14 s, is
`medium` and `long` (`formal/BUILD.bazel`).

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
- **Refusing a hopeless entry for good** (`dropHopeless`). The exception
  is safe only because the passed entry keeps its place; dropped, it is
  not there when the reset makes room.
- **Hopeless on this reading's line** (`hopelessNow`). Early in a window
  the pace line refuses nearly every ordinary entry on a chained pool;
  calling those hopeless would let later entries take the room they wait
  for as the line rises.
- **Skip** (any fitting entry passes). Starves a large entry behind a
  stream of small ones, and lets a later entry take a pool an earlier
  one needs (`skip`).
- **One refusal blocks everything** (`global`). A launch waiting for one
  pool would hold a screen on a pool it does not draw.
- **Decide, then charge at the start** (`startBeforeReserve`). Today's
  re-run checks admission again at its start, so production refuses
  rather than over-admits; the price is the 600 s claim and the repeated
  refusals F974 recorded (`docs/plan/followups/F974.tsv`, Main 451: one
  head refused and tried again 24 times in a row). Once the decision
  is the only check, a decision that does not charge over-admits.
- **Launches before turns** (`ownLaunchFirst`). F1083 as it happened:
  the workers spent the pool while the turn that reviews their work
  waited.
- **No default class** (`unclassed`). A coordinator in no list would
  have its turn ranked by the drainer's priority 3 and its launches by
  their own, and its launches would pass its waiting turn.

Not modeled, and what each would add:

- **The ramp and the reserve.** `tools/agents/admission.py:pool_target`
  moves the target with time; the model's target is fixed. "Hopeless"
  is judged on the reset's line, where the ramp has ended.
- **Chain holds and planning's preferred work.** They are terms of
  `Allowed`; the combined model checks them. In the set they would be
  more refusals of the same shape.
- **Messages to a waiting turn.** The model's entries ask once; their
  arrival never changes, which is the decided behavior.
- **More than two windows.** One reset is enough to show a passed entry
  served at it; `PassedServedAtReset` lets an entry wait on in the last
  window only if it is hopeless there.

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

## The plan (Main, 2026-11-19)

One land each, model first:

1. This model and this note (F1100).
2. Test first, the set in the reservation ledger and Decide in
   `tools/agents/admission.py`.
3. `tools/agents/deferred_launch.py` reduced to the starter and its
   views.
4. The drainer's turns and the screens moved into the set.

## Decided (Main, 2026-11-19)

1. **The hopeless exception: taken** (work conservation: capacity is not
   held idle behind work that cannot use it). Changed: the design keeps
   a passed entry's place and serves it at the reset; the model has time
   and a reset, and states `PassedServedAtReset`, red under
   `dropHopeless`.
2. **Hopeless against the whole predicate, on the reset's line.**
   Changed: the model's `Hopeless` was judged with pacing off at one
   reading; it is now `Allowed` at the reset's tick. The note states
   why a pacing refusal alone never makes an entry hopeless; the model
   states `PacedNeverHopeless` and `PacedBlocks`, red under the looser
   `hopelessNow`.
3. **A new message adds to the waiting entry and keeps its arrival.**
   Changed: the design says so ("A message to a waiting turn"); the
   model has no message event, and its arrivals never change.
4. **A coordinator's class, from the code.** The code gives a
   coordinator in no list one default, `UNKNOWN_CLASS`, for its turn and
   its launches alike; no finding, no row. Changed: the design cites the
   path; `tools/agents/admission_test.py` pins it (it passed on main);
   the model's class is the table's or one default, and states
   `OneClassPerOwner`, red under `unclassed`.
5. **One land each, model first.** Changed: "The plan", above.
