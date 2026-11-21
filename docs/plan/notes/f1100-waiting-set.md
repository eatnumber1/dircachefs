# F1100: admission owns the waiting set

russ, 2026-11-18 (`docs/plan/followups/F1100.tsv`): "If
admission correctly accounts, why have a held-launch queue at all?"
The answer here: admission owns the waiting set. A refused job is recorded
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
3. **Except a hopeless entry**: one that no release
   before the pool's reset lets in (below). It blocks nothing: capacity is
   not held idle behind work that cannot use it (work conservation: a
   pool's capacity unused at its reset is lost). It keeps its place: it is not
   refused for good and its arrival does not change, so at the reset,
   where it fits, it runs before every entry after it on its pools.
   Passing never starves it
   (`formal/admission_waiting_set.tla:PassedServedAtReset`,
   `formal/admission_waiting_set.tla:PriorityOrder`).
4. **And an exempt entry passes the pace line's holds** (below). An entry
   the pace line alone holds, at first hand or behind such an entry,
   blocks the ordinary entries after it on its pools, but not an exempt
   one (a duty's or an outage's claim). An entry held hard (refused with
   pacing off, or behind such an entry) blocks every entry after it.

**Hopeless, made precise.** Hopeless means that no release before the
pool's reset lets the entry in: it is refused under the whole predicate
on this window's reading of the pool, with nothing reserved and nothing
running on its pools, and the pace line where it stands at the reset.
The reading is the spend counted so far in the window, and it only
grows until a reset, the window's or a token's (admission refuses on it:
`tools/agents/admission.py:budget_refusal`'s
`latest["used_pct"] + reserved + (cost_bound or 0.0) > ceiling`, the
window's latest reading). So an entry hopeless once in a window is
hopeless until a reset
(`formal/admission_waiting_set.tla:HopelessUntilReset`), and the
exception never lets a later entry take room that a release could have
given it. At a reset the meter is zero and the entry is judged again.

A reset token zeroes a pool's meter mid-window and leaves its reset time
where it was (F1057; `tools/agents/dashboard_lanes.py:meter_reset`
records one, and `tools/agents/dashboard_lanes.py:recorded_resets` reads
the records). To the set a recorded token is an event that acts as the
model's `Reset` (`formal/admission_waiting_set.tla:Reset`): the meter is
zero and the set re-judges every hopeless entry on it. The model takes
a reset only at tick `WindowTicks`, where it also starts the next window;
a token's zeroed meter mid-window, with the time and the pace line
unmoved, is not modeled (below).

The pace line rises to the pool's target by the reset
(`tools/agents/admission.py:pace_line`, the target by the share of the
window gone), and the target term already bounds the ordinary path, so
at the reset the pace line refuses nothing the target admits. A pacing
refusal alone therefore never makes an entry hopeless: an entry the
pace line alone refuses only waits, and it blocks the later ordinary
entries on its pools
(`formal/admission_waiting_set.tla:PacedNeverHopeless`,
`formal/admission_waiting_set.tla:PacedBlocks`). Judging "hopeless" on
this reading's pace line instead would let later entries take, while the
line rises, the room it waits for (`hopelessNow`, below).

**Not on a zero meter.** The window's reading is not replaced by a zero
meter, which "nothing reserved or running" might suggest. Judged on a
zero meter (the diff below, not committed), nothing in these cells is
ever hopeless, since every entry fits an empty pool:

```capture=docs/plan/notes/f1100-waiting-set/captures/zero_meter_model.diff.log
diff --git a/formal/admission_waiting_set.tla b/formal/admission_waiting_set.tla
index 8309600de..99a7f871c 100644
--- a/formal/admission_waiting_set.tla
+++ b/formal/admission_waiting_set.tla
@@ -70,6 +70,7 @@ SumOver(S) == IF S = {} THEN 0
               ELSE LET x == CHOOSE x \in S : TRUE
                    IN CostOf[x] + SumOver(S \ {x})
 Max(a, b) == IF a >= b THEN a ELSE b
+ZeroNothing == [x \in Entries |-> "refused"]
 
 (* An entry's life: "absent" (not yet asked), "waiting" (in the set),     *)
 (* "reserved" (admitted and charged, not yet started), "running",         *)
@@ -107,7 +108,7 @@ P(p, e, st, t, pacing) == INSTANCE admission_combined WITH
     phase <- [x \in Entries |-> IF x \in Slot(st, p) THEN "running"
                                 ELSE "idle"],
     done <- [x \in Entries |-> 0], spent <- 0,
-    meter <- meter[p] + SumOver(Held(st, p)),
+    meter <- (IF st = ZeroNothing THEN 0 ELSE meter[p]) + SumOver(Held(st, p)),
     held <- {}, ended <- {}, aged <- {},
     tick <- t, claim <- ClaimOf, chainHold <- 0, planned <- 0,
     readSince <- [x \in Entries |-> FALSE]
@@ -142,7 +143,7 @@ Nothing == [x \in Entries |-> "done"]
 (* alone never makes an entry hopeless; it only waits. hopelessHeld       *)
 (* judges it with the held charges and the slots counted, not as          *)
 (* released, so a release in the window can make it fit again.            *)
-HeldView == IF SetVariant = "hopelessHeld" THEN status ELSE Nothing
+HeldView == IF SetVariant = "hopelessHeld" THEN status ELSE ZeroNothing
 Hopeless(e) == ~AllowedAt(e, HeldView, WindowTicks, TRUE)
 (* hopelessNow's looser judgement: on the pace line of this reading.      *)
 WalkHopeless(e) == IF SetVariant = "hopelessNow"
```

Every cell was run again with it applied to `formal/admission_waiting_set.tla`
at 17a934cca (each capture's `code:` line says so), and the diff was then
reverted. The design's cell fails `EventuallyServed`: in the model's last
window t1's spend leaves pA at 1, so l1 (cost 2, target 2) cannot fit
before the model ends. On a zero meter it is not hopeless, so it waits
for ever, and as an entry that is not hopeless it would hold pA for every
entry after it, which is strict head of line (`hopelessBlocks`) in
another form:

```capture=docs/plan/notes/f1100-waiting-set/captures/zero_meter_admission_waiting_set_test.log
State 13: <WalkStep line 239, col 5 to line 256, col 70 of module admission_waiting_set>
/\ own = [t1 |-> "c1", l1 |-> "c1", l2 |-> "c2", s1 |-> "c1"]
/\ meter = [pA |-> 1, pB |-> 0]
/\ tick = 2
/\ arr = [t1 |-> 1, l1 |-> 2, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 2
/\ seq = 3
/\ pending = FALSE
/\ pblk = {}
/\ todo = <<>>
/\ status = [t1 |-> "done", l1 |-> "waiting", l2 |-> "absent", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]

State 14: Stuttering
```

```capture=docs/plan/notes/f1100-waiting-set/captures/zero_meter_admission_waiting_set_test.log
Error: Temporal properties were violated.

Error: The following behavior constitutes a counter-example:
```

`dropHopeless` loses its counterexample (nothing is hopeless, so nothing
is dropped), and the other fifteen cells (the held turn's cell, its
exempt cell, the witness and the twelve other controls) give the results
they give without the diff:

```capture=docs/plan/notes/f1100-waiting-set/captures/zero_meter_known_bug_admission_waiting_set_drop_hopeless_test.log
tlc_test: TLC exited with status 0
tlc_test: FAIL: expected TLC to report a violation (exit status 12 or 13), got 0
```

So the definition stays on the window's reading, which is what admission
refuses on, and the comment above
`formal/admission_waiting_set.tla:Hopeless` says so.
`PriorityOrder`, `ServedWhenFits`, `EventuallyServed` and
`PassedServedAtReset` are not weakened by it beyond what the exception
means: they let pass, or let wait, only an entry that no release before
the reset could serve.

**An exempt entry and the pace line.** F888's guarantee, which F1030
gives (russ, 2026-11-17, in `docs/plan/followups/F1030.tsv`: "yes to
exempting agents controlling quota from being gated by pools they
control"): a duty's turn that fits the physical meter is not refused for
pacing (`formal/admission_combined.tla:DutyAdmitted`). Head of line would
break it by proxy: a duty behind an entry the pace line holds would wait
for the line as surely as if it were paced itself. So the walk keeps two
blocked sets, `blk` for entries held hard and `pblk` for entries the
pace line alone holds, and an exempt entry is blocked by `blk` only.
`formal/admission_waiting_set.tla:DutyAdmitted` states the guarantee
over the set: with no event pending, an exempt entry that fits the
physical meter (`formal/admission_combined.tla:Fits`) waits only behind
an earlier entry held hard.

The trade-off: an exempt entry passes ordinary entries before it in the
order, of a better class too, while the pace line holds them; they keep
their places and run as the line rises (`EventuallyServed`), but the
exempt entry may take the room they were pacing toward.
`PriorityOrder`, `OwnTurnFirst` and `ServedWhenFits` carry that one
exception (`formal/admission_waiting_set.tla:Passes`); `paceBlocksExempt`
is the walk without it, and breaks `DutyAdmitted`.

`formal/admission_combined.tla:Paced` exempts a deciding claim of every
class from pacing. The code has the same rule except for turns,
whose deciding claim keeps the class gate (see
`tools/agents/admission.py:week_pace_exempt`), and on the API credit,
whose pace line keeps the class gate for every job (`pace_exempt`).
The walk asks each pool's own rule
(`tools/agents/admission.py:_passes_pace_hold`) of the job's claim
alone (`claim_week_pace_exempt`, `claim_pace_exempt`), as `Exempt` is
the entry's: the pool picks the class gate, and a pool no chain draws,
which neither pace line paces, exempts no job by itself: only an
outage's work or an exempt claim passes the hold of a paced entry that
draws it (in `tools/agents/admission_test.py`,
`test_ordinary_work_waits_behind_a_paced_hold_on_an_unchained_pool`
and `test_ordinary_work_waits_behind_a_paced_hold_on_unchained_credit`).
No entry in these cells has a deciding claim.

The reservation is made before the start. An admitted job that has not
started yet already holds its charge and its slot, so the next walk
counts it: that is what `CLAIM_SECONDS` approximated, and why it goes.
A start that fails or crashes releases the reservation, as the ledger
releases any other (`formal/admission_reservation_release.tla`), and that
release is an event. Running work is never displaced.

**The events.** A request; a run's end (a slot frees); a meter reading
(a lag passes and held charges are released,
`tools/agents/admission_reservations.py:Ledger.reconcile`, and the pace
line has risen); the pool's reset; a recorded reset token (it acts as
the reset, "Hopeless, made precise"); a failed start; a cancel; a
message that joins a waiting turn. Never a timer.

**A message to a waiting turn.** The
entry is in the ledger; the messages stay in the coordinator's inbox. A
new message to a coordinator whose turn waits adds to that entry (its
cost bound and its claims become the batch's) and keeps the entry's
arrival. Replacing the entry would give a busy coordinator a new arrival
on every message, and a coordinator that is sent messages faster than
the pool frees would never reach the head of its class. When the
message is deciding and its recorded sender's class is better than the
entry's, the entry takes the sender's name and so its class, as
`tools/agents/foreman_session.py:turn_coordinator` chooses for a batch:
its own name, or the deciding sender of the best class better than its
own. That choice is pinned through the production function by
`tools/agents/foreman_session_test.py:test_a_class_1_senders_deciding_message_makes_the_turn_class_1`
(a class-1 sender's deciding message makes the turn the sender's; a
message that is not deciding, a sender of no better class, a sender in
no list and no recorded sender leave it the coordinator's own), so no
test is added. The model: `Message` joins a deciding sender to a waiting
turn and keeps its arrival;
`formal/admission_waiting_set.tla:InheritsBetterClass` says the entry is
never in a worse class than a sender that joined it; `keepClass` keeps
the old class and breaks it.

**One class per name.**
An entry's owner is the `--coordinator` NAME its request carries, not a
session. A turn and the launches that carry one name get one class, the
class table's (`tools/agents/config/priority_classes.toml`) or, for a
name in no list, the one default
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
Ran 187 tests in 2.517s

OK
```

One ordering outside admission differs:
`tools/agents/dashboard_lanes.py:deferral_rank` wakes deferred
coordinators by their own class
(`tools/agents/priority_class.py:state_class`), not the class a turn
inherited from a deciding sender. For a coordinator in no list both are
3; the set, which orders entries by the class the request carried,
retires that sweep (below).

**What OwnTurnFirst guarantees** (F1083). Per name: no launch that
carries NAME is admitted while a turn that carries NAME, asked before it
on a pool they share, waits (unless the launch is exempt and the pace
line alone holds the turn). A coordinator whose jobs all carry its own
name gets F1083's order from the set: its waiting turn comes before the
launches it asks for after it. That needs the turn to be in the set:
today a drainer's refused turn is in none, and the new launch is
admitted past it. For a coordinator whose jobs span names the property
says less. A turn that inherited a deciding sender's class carries the
sender's name, and so do the workers it starts; they rank with the
sender's jobs, not the coordinator's. The coordinator's next turn, under
its own name, is another name's: its earlier workers, of the better
class, come before it in the order and may take the pool it waits for.
F1083 is then not given by the order, and no property of this model
claims it.

**A held turn and a free pool.** On 2026-11-20 (row
`docs/plan/followups/F1156.tsv` gives the time as "04:3x PST")
Yubaba (local, one slot) and the NVIDIA free tier sat idle while 15
foremen were held at the Claude week's pace line: a worker on a free
model starts only when a coordinator's turn dispatches it, and the turns
run on Max. The design: **the starter of the set launches queued
free-model work itself**. A coordinator's turn may queue work for a free
pool as an entry of the set (a launch's argv and its launcher's
environment, as a held launch's record has today), and the walk admits
it when the pool has a free slot, with no turn of its coordinator. Why
this one, not a cheap dispatch turn on a free or local model:

- The set already has a starter of admitted entries
  (`tools/agents/deferred_launch.py:sweep` starts a held launch's argv
  again in its launcher's environment, `start_again`, with no turn), and
  a free pool is decided by its slots; queued work is an entry that has
  not been refused yet.
- A dispatch turn is a coordinator turn: it reads the inbox and decides
  what to run, so on a weaker model it decides worse, and it is another
  turn per coordinator for the set to order. The work to run is already
  known when it is queued; starting it needs no judgement.
- Today's nearest mechanism, `tools/agents/deferred_launch.py:idle_pools`,
  only tells the launcher that a free pool is idle: a message to a
  coordinator whose turn is the one held.

The price is that a coordinator must queue free-model work ahead, in a
turn it already has; that is the set's step 3 or 4 below. F869 (row
`docs/plan/followups/F869.tsv`, mark-metered pools) gives Yubaba and
NVIDIA admission's semantics so they can be counted at all; this model
takes them abstractly, as a pool with no meter bounded by its slots
(`FreeOf`), and does not build F869.

The model: `Queued` is the work queued in the set from the start, and
`formal/admission_waiting_set.tla:FreePoolNotIdle` says that with no
event pending, while a coordinator's turn waits, the work it queued for
a free pool with a free slot is not left unasked or waiting.
`turnDispatches` is today's: such work asks only while a turn of its
coordinator runs, and it breaks the property.

## The model

`formal/admission_waiting_set.tla`, a new module that instances
`formal/admission_combined.tla` once per pool and entry
(`admission_waiting_set.tla:P`), rather than a term of the combined
module. The row (`docs/plan/followups/F1100.tsv`) asks for the model "as
a term of formal/admission_combined.tla"; this departs from it for the
reasons below:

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
  checks those terms, and this one checks the set's order. A free pool
  (`FreeOf`) is not instanced: it has no meter and admits while it has a
  free slot.
- Time is `WindowTicks` ticks of a window and `Windows` windows. A tick
  is the refresh unit's reading at a later time (the pace line has
  risen: an event). `Reset`, at the window's end, zeroes the meter and
  releases the ended runs' charges; reserved and running entries keep
  theirs into the new window.
- `Hopeless` is `Allowed` refused at tick `WindowTicks`, with pacing on,
  on the pool's reading as it stands, with nothing reserved or running.
- An entry's owner is a variable, `own`, the name it asked with until a
  deciding sender's message of a better class gives a turn that sender's
  name; its class is that name's in `ClassTable`, or `DefaultClass` for
  a name in no list.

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
may fail to start. No free pool, no queued work and no messages.

**The held turn's cell** (`formal/MC_admission_waiting_set_turns.tla`).
Coordinator c1, in no list, owns a turn t1 on pA (no exempt claim) and
has queued a launch f1 for the free pool pF (one slot, no meter); c2
(class 1) owns a launch l2 on pA and may send t1 one deciding message.
pA is as in the first cell; every cost and spend is 1.
`CellClaimOutage` gives l2 an outage claim: once c2's message gives t1
c2's name, l2 is an exempt launch of t1's name, so the cell reaches
`OwnTurnFirst`'s exception (`formal/MC_admission_waiting_set_turns_exempt.cfg`,
the design with every property, and the witness below).

| Property | Says |
|---|---|
| `NoOverAdmission` | on every pool, what admission has let in (decided, reserved or running) never passes the slots, the screen rule or the pool's own limit, never below its target (`formal/admission_combined.tla:ExemptCeiling`), counting the reading and the held charges; also between a decision and its start; a free pool's slots only |
| `PriorityOrder` | no step admits an entry while an entry before it in the order (class, then arrival) that shares a pool with it, and that is not hopeless, still waits, unless the admitted entry is exempt and the pace line alone holds the other (`Passes`) |
| `OwnTurnFirst` | F1083, per name: no step admits a launch that carries a name while a turn that carries it, asked before it and sharing a pool, still waits (with the same exception) |
| `ServedWhenFits` | with no event pending and no walk under way, every waiting entry is refused, or an entry before it on a pool it shares, and that a release could serve (not hopeless), still waits (for an exempt entry, one held hard): a walk would admit nothing more (Decide is maximal) |
| `DutyAdmitted` | F888's guarantee over the set: with no event pending, an exempt entry that fits the physical meter waits only behind an earlier entry held hard, never behind the pace line or an entry it alone holds |
| `EventuallyServed` | every waiting entry is admitted, cancelled, or hopeless; under weak fairness of the walk, readings, time, the reset, starts and ends, with no fairness for requests, messages, failed starts or cancels |
| `PassedServedAtReset` | a hopeless entry waiting before the model's last window is admitted or cancelled, unless it is hopeless again in the last window; it is never refused for good |
| `PacedNeverHopeless` | an entry the pace line alone refuses (admitted with pacing off) is never hopeless to the walk |
| `PacedBlocks` | such an entry, reached unblocked by the walk, blocks its pools (for the ordinary entries at least) for the rest of the walk |
| `HopelessUntilReset` | an entry hopeless in a window stays hopeless until a reset (the model's `Reset`, which a recorded token acts as) |
| `WaitingHopelessUntilReset` | the same for an entry that waits in both states, the only one the walk and the properties judge `Hopeless` of; `HopelessUntilReset` implies it, and `hopelessHeld` breaks it |
| `OwnTurnNeverPassed` | `OwnTurnFirst` without its exception; checked only by the witness, where the design must break it, so that the exception is shown to be reached |
| `OneClassPerOwner` | every job that carries one name and has asked, turn or launch, is in one class; it holds by the definition of the class in the design, so no control breaks it (`unclassed` is caught by `OwnTurnFirst`) |
| `InheritsBetterClass` | a waiting turn's entry is never in a worse class than a deciding sender whose message joined it |
| `FreePoolNotIdle` | with no event pending, while a coordinator's turn waits, the work it queued for a free pool with a free slot is not left unasked or waiting |

Why `PacedNeverHopeless` holds: an entry admitted with pacing off in
the present state is admitted with pacing off with nothing reserved or
running (fewer charges and slots), and at the reset's tick the pace term
is the target term; so it is admitted on the reset's line, and is not
hopeless.

The design's runs, the first cell checking every property but
`InheritsBetterClass` and `FreePoolNotIdle` (it has no message and no
free pool), the held turn's cell checking all of them:

```capture=docs/plan/notes/f1100-waiting-set/captures/admission_waiting_set_test.log
273341 states generated, 85678 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 36.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 7 and the 95th percentile is 3).
Finished in 07min 42s at (2026-11-20 16:26:00)
tlc_test: TLC exited with status 0
tlc_test: PASS: no error found
```

```capture=docs/plan/notes/f1100-waiting-set/captures/admission_waiting_set_turns_test.log
15899 states generated, 4742 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 23.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 7 and the 95th percentile is 3).
Finished in 12s at (2026-11-20 16:31:15)
tlc_test: TLC exited with status 0
tlc_test: PASS: no error found
```

Before the model change (the commit with the properties and the old
walk), the design cells fail on them: t1, the duty turn, waits behind
l1, which the pace line alone holds at tick 0; and t1 waits on pA while
the work for pF has not asked:

```capture=docs/plan/notes/f1100-waiting-set/captures/red_admission_waiting_set_test.log
State 6: <WalkStep line 219, col 5 to line 234, col 70 of module admission_waiting_set>
/\ own = [t1 |-> "c1", l1 |-> "c1", l2 |-> "c2", s1 |-> "c1"]
/\ meter = [pA |-> 0, pB |-> 0]
/\ tick = 0
/\ arr = [t1 |-> 2, l1 |-> 1, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ seq = 3
/\ pending = FALSE
/\ pblk = {}
/\ todo = <<>>
/\ status = [t1 |-> "waiting", l1 |-> "waiting", l2 |-> "absent", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/red_admission_waiting_set_test.log
Error: Invariant ServedWhenFits is violated.
```

```capture=docs/plan/notes/f1100-waiting-set/captures/red_admission_waiting_set_turns_test.log
State 3: <WalkStep line 219, col 5 to line 234, col 70 of module admission_waiting_set>
/\ own = [t1 |-> "c1", f1 |-> "c1", l2 |-> "c2"]
/\ meter = [pA |-> 0, pF |-> 0]
/\ tick = 0
/\ arr = [t1 |-> 1, f1 |-> 0, l2 |-> 0]
/\ blk = {}
/\ window = 1
/\ seq = 2
/\ pending = FALSE
/\ pblk = {}
/\ todo = <<>>
/\ status = [t1 |-> "waiting", f1 |-> "absent", l2 |-> "absent"]
/\ sent = [t1 |-> {}, f1 |-> {}, l2 |-> {}]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/red_admission_waiting_set_turns_test.log
Error: Invariant FreePoolNotIdle is violated.
```

## The known bugs

Each puts one mistake back (`formal/known_bugs/admission_waiting_set_*.cfg`)
and finds its counterexample:

| Variant | The mistake | Breaks | The counterexample |
|---|---|---|---|
| `skip` | a refused entry blocks nothing: any fitting entry passes; run with no duty claim (`CellClaimNone`) | `PriorityOrder` | at tick 0 the pace line holds l2 (class 1) on pA; s1, asked after it, passes it on pB |
| `global` | a refused entry blocks every pool | `ServedWhenFits` | l1, held by the pace line on pA, blocks pB too; s1, on pB alone, waits though it fits |
| `startBeforeReserve` | a decision charges nothing until the job starts: the `CLAIM_SECONDS` world | `NoOverAdmission` | t1 is decided, not started; the next request's walk sees pA's slot free and lets l2 in too: two on one slot |
| `ownLaunchFirst` | a launch ranks before a turn of its class | `OwnTurnFirst` | t1 waits for pA's slot; l2 fails to start; l1, asked after t1, takes the slot |
| `hopelessBlocks` | strict head of line: a hopeless entry still blocks | `EventuallyServed` | in the second window l2's spend leaves pA at 1, so l1 (cost 2, target 2) cannot fit; t1, the duty turn behind it, fits the limit (1 + 1 <= 3) and waits for ever |
| `dropHopeless` | a hopeless entry is refused for good, out of the set | `PassedServedAtReset` | t1's spend leaves pA at 1 and l1 is dropped; the reset frees pA and l1 is never served |
| `hopelessNow` | hopeless judged on this reading's pace line, not the reset's | `PacedNeverHopeless` | l1 asks at tick 0, where pA's pace line is 0; it fits on the reset's line, and the walk calls it hopeless |
| `hopelessNow` (`hopeless_now_blocks.cfg`) | the same, checked against the walk | `PacedBlocks` | l1, paced at tick 0, is reached unblocked and blocks nothing; t1 is still to walk |
| `unclassed` | a name in no list has no class: each job ranks by its own priority | `OwnTurnFirst` | t1 ranks 3 (the drainer's priority), l1 1; t1 waits for pA, l2 fails to start, and l1, asked after t1, takes the slot |
| `paceBlocksExempt` | an entry the pace line alone holds blocks exempt entries too | `DutyAdmitted` | l1 waits at tick 0, held by the pace line alone; t1, the duty turn asked after it, fits the physical meter and waits behind it |
| `turnDispatches` | today's: work for a free pool asks only while its coordinator's turn runs | `FreePoolNotIdle` | t1 waits at tick 0 on pA's pace line; f1 has not asked and pF is idle |
| `keepClass` | a deciding message from a better class joins a waiting turn, which keeps its class | `InheritsBetterClass` | c2's deciding message joins t1, which stays in class 3 |
| `hopelessHeld` | hopeless judged with the held charges and slots counted, not as released; held turn's cell | `WaitingHopelessUntilReset` | at tick 1 t1 is reserved on pA's one slot; l2 asks and waits, hopeless only because of t1's slot; t1 fails to start, and in the same window l2 fits |

These are the model's red: each failing run shows the property catching
the mistake it names.

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_skip_test.log
State 6: <WalkStep line 238, col 5 to line 255, col 70 of module admission_waiting_set>
/\ own = [t1 |-> "c1", l1 |-> "c1", l2 |-> "c2", s1 |-> "c1"]
/\ meter = [pA |-> 0, pB |-> 0]
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 0, l2 |-> 1, s1 |-> 2]
/\ blk = {}
/\ window = 1
/\ seq = 3
/\ pending = FALSE
/\ pblk = {}
/\ todo = <<>>
/\ status = [t1 |-> "absent", l1 |-> "absent", l2 |-> "waiting", s1 |-> "reserved"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_skip_test.log
tlc_test: PASS: found the expected violation: Action property PriorityOrder is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_global_test.log
State 6: <WalkStep line 238, col 5 to line 255, col 70 of module admission_waiting_set>
/\ own = [t1 |-> "c1", l1 |-> "c1", l2 |-> "c2", s1 |-> "c1"]
/\ meter = [pA |-> 0, pB |-> 0]
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 1, l2 |-> 0, s1 |-> 2]
/\ blk = {}
/\ window = 1
/\ seq = 3
/\ pending = FALSE
/\ pblk = {}
/\ todo = <<>>
/\ status = [t1 |-> "absent", l1 |-> "waiting", l2 |-> "absent", s1 |-> "waiting"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_global_test.log
tlc_test: PASS: found the expected violation: Invariant ServedWhenFits is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_start_before_reserve_test.log
State 6: <WalkStep line 238, col 5 to line 255, col 70 of module admission_waiting_set>
/\ own = [t1 |-> "c1", l1 |-> "c1", l2 |-> "c2", s1 |-> "c1"]
/\ meter = [pA |-> 0, pB |-> 0]
/\ tick = 1
/\ arr = [t1 |-> 1, l1 |-> 0, l2 |-> 2, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ seq = 3
/\ pending = FALSE
/\ pblk = {}
/\ todo = <<>>
/\ status = [t1 |-> "admitted", l1 |-> "absent", l2 |-> "admitted", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_start_before_reserve_test.log
tlc_test: PASS: found the expected violation: Invariant NoOverAdmission is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_own_launch_first_test.log
State 10: <WalkStep line 238, col 5 to line 255, col 70 of module admission_waiting_set>
/\ own = [t1 |-> "c1", l1 |-> "c1", l2 |-> "c2", s1 |-> "c1"]
/\ meter = [pA |-> 0, pB |-> 0]
/\ tick = 2
/\ arr = [t1 |-> 2, l1 |-> 3, l2 |-> 1, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ seq = 4
/\ pending = FALSE
/\ pblk = {}
/\ todo = <<"t1">>
/\ status = [t1 |-> "waiting", l1 |-> "reserved", l2 |-> "done", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_own_launch_first_test.log
tlc_test: PASS: found the expected violation: Action property OwnTurnFirst is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_blocks_test.log
State 19: <WalkStep line 238, col 5 to line 255, col 70 of module admission_waiting_set>
/\ own = [t1 |-> "c1", l1 |-> "c1", l2 |-> "c2", s1 |-> "c1"]
/\ meter = [pA |-> 1, pB |-> 1]
/\ tick = 2
/\ arr = [t1 |-> 4, l1 |-> 3, l2 |-> 2, s1 |-> 1]
/\ blk = {}
/\ window = 2
/\ seq = 5
/\ pending = FALSE
/\ pblk = {}
/\ todo = <<>>
/\ status = [t1 |-> "waiting", l1 |-> "waiting", l2 |-> "done", s1 |-> "done"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]

State 20: Stuttering
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_blocks_test.log
tlc_test: PASS: found the expected violation: Temporal properties were violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_drop_hopeless_test.log
State 11: <Reset line 309, col 5 to line 315, col 57 of module admission_waiting_set>
/\ own = [t1 |-> "c1", l1 |-> "c1", l2 |-> "c2", s1 |-> "c1"]
/\ meter = [pA |-> 0, pB |-> 0]
/\ tick = 0
/\ arr = [t1 |-> 1, l1 |-> 2, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 2
/\ seq = 3
/\ pending = TRUE
/\ pblk = {}
/\ todo = <<>>
/\ status = [t1 |-> "done", l1 |-> "refused", l2 |-> "absent", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_drop_hopeless_test.log
tlc_test: PASS: found the expected violation: Temporal properties were violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_now_test.log
State 2: <Request line 212, col 5 to line 220, col 51 of module admission_waiting_set>
/\ own = [t1 |-> "c1", l1 |-> "c1", l2 |-> "c2", s1 |-> "c1"]
/\ meter = [pA |-> 0, pB |-> 0]
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 1, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ seq = 2
/\ pending = FALSE
/\ pblk = {}
/\ todo = <<"l1">>
/\ status = [t1 |-> "absent", l1 |-> "waiting", l2 |-> "absent", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_now_test.log
tlc_test: PASS: found the expected violation: Invariant PacedNeverHopeless is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_now_blocks_test.log
State 5: <WalkStep line 238, col 5 to line 255, col 70 of module admission_waiting_set>
/\ own = [t1 |-> "c1", l1 |-> "c1", l2 |-> "c2", s1 |-> "c1"]
/\ meter = [pA |-> 0, pB |-> 0]
/\ tick = 0
/\ arr = [t1 |-> 2, l1 |-> 1, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ seq = 3
/\ pending = FALSE
/\ pblk = {}
/\ todo = <<"t1">>
/\ status = [t1 |-> "waiting", l1 |-> "waiting", l2 |-> "absent", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_now_blocks_test.log
tlc_test: PASS: found the expected violation: Action property PacedBlocks is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_unclassed_test.log
State 10: <WalkStep line 238, col 5 to line 255, col 70 of module admission_waiting_set>
/\ own = [t1 |-> "c1", l1 |-> "c1", l2 |-> "c2", s1 |-> "c1"]
/\ meter = [pA |-> 0, pB |-> 0]
/\ tick = 2
/\ arr = [t1 |-> 2, l1 |-> 3, l2 |-> 1, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ seq = 4
/\ pending = FALSE
/\ pblk = {}
/\ todo = <<"t1">>
/\ status = [t1 |-> "waiting", l1 |-> "reserved", l2 |-> "done", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_unclassed_test.log
tlc_test: PASS: found the expected violation: Action property OwnTurnFirst is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_pace_blocks_exempt_test.log
State 6: <WalkStep line 238, col 5 to line 255, col 70 of module admission_waiting_set>
/\ own = [t1 |-> "c1", l1 |-> "c1", l2 |-> "c2", s1 |-> "c1"]
/\ meter = [pA |-> 0, pB |-> 0]
/\ tick = 0
/\ arr = [t1 |-> 2, l1 |-> 1, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ seq = 3
/\ pending = FALSE
/\ pblk = {}
/\ todo = <<>>
/\ status = [t1 |-> "waiting", l1 |-> "waiting", l2 |-> "absent", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_pace_blocks_exempt_test.log
tlc_test: PASS: found the expected violation: Invariant DutyAdmitted is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_turn_dispatches_test.log
State 3: <WalkStep line 238, col 5 to line 255, col 70 of module admission_waiting_set>
/\ own = [t1 |-> "c1", f1 |-> "c1", l2 |-> "c2"]
/\ meter = [pA |-> 0, pF |-> 0]
/\ tick = 0
/\ arr = [t1 |-> 1, f1 |-> 0, l2 |-> 0]
/\ blk = {}
/\ window = 1
/\ seq = 2
/\ pending = FALSE
/\ pblk = {}
/\ todo = <<>>
/\ status = [t1 |-> "waiting", f1 |-> "absent", l2 |-> "absent"]
/\ sent = [t1 |-> {}, f1 |-> {}, l2 |-> {}]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_turn_dispatches_test.log
tlc_test: PASS: found the expected violation: Invariant FreePoolNotIdle is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_keep_class_test.log
State 5: <Message line 329, col 5 to line 335, col 75 of module admission_waiting_set>
/\ own = [t1 |-> "c1", f1 |-> "c1", l2 |-> "c2"]
/\ meter = [pA |-> 0, pF |-> 0]
/\ tick = 0
/\ arr = [t1 |-> 2, f1 |-> 1, l2 |-> 0]
/\ blk = {}
/\ window = 1
/\ seq = 3
/\ pending = TRUE
/\ pblk = {}
/\ todo = <<>>
/\ status = [t1 |-> "waiting", f1 |-> "reserved", l2 |-> "absent"]
/\ sent = [t1 |-> {"c2"}, f1 |-> {}, l2 |-> {}]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_keep_class_test.log
tlc_test: PASS: found the expected violation: Invariant InheritsBetterClass is violated
```

`hopelessHeld`: l2 waits behind t1's reserved slot, and t1's failed
start lets it in within the window:

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_held_test.log
/\ status = [t1 |-> "reserved", f1 |-> "reserved", l2 |-> "waiting"]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_held_test.log
/\ status = [t1 |-> "done", f1 |-> "reserved", l2 |-> "waiting"]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_held_test.log
tlc_test: PASS: found the expected violation: Action property WaitingHopelessUntilReset is violated
```

The witness, not a bug: c2's message gives t1 c2's name, and l2, an
exempt launch of that name asked after t1, is reserved while the pace
line alone holds t1 at tick 0. The design with every property passes
in the same cell (`admission_waiting_set_turns_exempt_test`).

```capture=docs/plan/notes/f1100-waiting-set/captures/admission_waiting_set_witness_exempt_launch_test.log
/\ own = [t1 |-> "c2", f1 |-> "c1", l2 |-> "c2"]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/admission_waiting_set_witness_exempt_launch_test.log
/\ status = [t1 |-> "waiting", f1 |-> "reserved", l2 |-> "reserved"]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/admission_waiting_set_witness_exempt_launch_test.log
tlc_test: PASS: found the expected violation: Action property OwnTurnNeverPassed is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/admission_waiting_set_turns_exempt_test.log
tlc_test: PASS: no error found
```

A liveness counterexample needs much of the graph: before the pace
line and the reset were modeled, `hopelessBlocks`' target timed out at
the `short` timeout with 401 distinct states found. The run times below
are the captures' (`docs/plan/notes/f1100-waiting-set/captures/`), and
`formal/BUILD.bazel` sizes each target from them (the margin is below).
`hopelessBlocks` took 2 min 7 s
(`known_bug_admission_waiting_set_hopeless_blocks_test.log`) and
`dropHopeless` 1 min 5 s
(`known_bug_admission_waiting_set_drop_hopeless_test.log`), and both are
`medium` and `moderate` (300 s). The held turn's cell, 4,742 distinct
states in 12 s (`admission_waiting_set_turns_test.log`, above), is
`small` and `short`. The design's cell, 85,678 distinct states in
7 min 42 s with one worker (`admission_waiting_set_test.log`, above), is
`medium` and `eternal` (3600 s).

The margin: each of these three cells is listed in
`formal/tlc_measured.tsv` with its captured run, and
`formal/dcfs_modules_test.py:TlcTimeoutBudgetTest` holds its timeout to
at least `moderate` and above that run, with its `workers` named. That
is the TLC budget rule: a timeout is only a hang guard, checked against
a measured run (`docs/rules/style/load-agnostic-tests.md`;
`docs/plan/followups/F1143.tsv`), and the table is where the check reads
the run, so listing the cells puts their sizing under the check instead
of in a comment. The design cell keeps `eternal` for headroom: on a
loaded host a guard that fires on a slow run would say a test hung that
did not.
`TlcTimeoutBudgetTest.test_the_waiting_set_design_cell_is_measured`
came first for the design cell, and fails before the table lists it:

```capture=docs/plan/notes/f1100-waiting-set/captures/red_dcfs_modules_test.log
AssertionError: (85678, 462.0, 1) != None
```

`TlcTimeoutBudgetTest.test_the_waiting_set_liveness_cells_are_measured`
came first for `hopelessBlocks` and `dropHopeless`, and fails before the
table lists them:

```capture=docs/plan/notes/f1100-waiting-set/captures/red_liveness_dcfs_modules_test.log
AssertionError: (78336, 127.0, 1) != None
```

A capture's `date:` is when its run ended. Where a header was written
before its run, it was rewritten from the run's own end: the later of
TLC's `Finished ... at` time and the start plus Bazel's `Elapsed time`.

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_blocks_test.log
Finished in 02min 07s at (2026-11-20 16:29:52)
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_drop_hopeless_test.log
Finished in 01min 05s at (2026-11-20 16:30:59)
```

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_blocks_test_short_timeout.log
//formal:known_bug_admission_waiting_set_hopeless_blocks_test           TIMEOUT in 60.3s
```

## What the model rejected

- **Strict head of line** (`hopelessBlocks`). An
  entry that cannot fit until the window resets holds its pools until
  the reset. Behind it can be a duty's turn, whose guarantee
  (`formal/admission_combined.tla:DutyEventuallyAdmitted`: admitted unless
  the spend leaves no room under the limit) the set would then break.
  With the exception, an entry that a release could serve still holds
  its pools, so `PriorityOrder` holds for every entry the order can
  help.
- **Hopeless on a zero meter.** Nothing that fits an empty
  pool is ever hopeless, so the exception never applies and the design
  is strict head of line again; `EventuallyServed` fails (above).
- **Refusing a hopeless entry for good** (`dropHopeless`). The exception
  is safe only because the passed entry keeps its place; dropped, it is
  not there when the reset makes room.
- **Hopeless on this reading's line** (`hopelessNow`). Early in a window
  the pace line refuses nearly every ordinary entry on a chained pool;
  calling those hopeless would let later entries take the room they wait
  for as the line rises.
- **A paced entry holds an exempt one** (`paceBlocksExempt`). It refuses
  a duty's turn for pacing by proxy, which F888's guarantee rules out.
- **Skip** (any fitting entry passes). Starves a large entry behind a
  stream of small ones, and lets a later entry take a pool an earlier
  one needs (`skip`).
- **One refusal blocks everything** (`global`). A launch waiting for one
  pool would hold a screen on a pool it does not draw.
- **Decide, then charge at the start** (`startBeforeReserve`). Today's
  re-run checks admission again at its start, so production refuses
  rather than over-admits; the price is the 600 s claim and the repeated
  refusals F974 recorded (`docs/plan/followups/F974.tsv`: one
  head refused and tried again 24 times in a row). Once the decision
  is the only check, a decision that does not charge over-admits.
- **Launches before turns** (`ownLaunchFirst`). F1083 as it happened:
  the workers spent the pool while the turn that reviews their work
  waited.
- **No default class** (`unclassed`). A coordinator in no list would
  have its turn ranked by the drainer's priority 3 and its launches by
  their own, and its launches would pass its waiting turn.
- **A message keeps the turn's class** (`keepClass`). A deciding
  sender's work would wait in the coordinator's worse class.
- **Free work waits for a turn** (`turnDispatches`). A turn held on a
  paid pool leaves the free pools idle.

Not modeled, and what each would add:

- **The ramp and the reserve.** `tools/agents/admission.py:pool_target`
  moves the target with time; the model's target is fixed. "Hopeless"
  is judged on the reset's line, where the ramp has ended.
- **Chain holds and planning's preferred work.** They are terms of
  `Allowed`; the combined model checks them. In the set they would be
  more refusals of the same shape.
- **A message's cost and claims.** A message joins a turn's entry with
  its sender only: the batch's cost bound and claims do not change.
- **The pace line's floor.** `tools/agents/admission.py:pace_refusal`
  compares the draw with the larger of the line and the job's own bound,
  so one job fits at a window's start (F1082); the combined model's
  `PaceLine` has no such floor, and at tick 0 it holds every ordinary
  entry on a chained pool. The traces above that start at tick 0 would,
  in the code, start one tick later. A contract the model leaves out is
  a defect: row F1159 gives `PaceLine` the floor,
  after this lands.
- **More than one exempt entry.** Both cells assume
  `formal/admission_waiting_set.tla:OneExemptEntry`. `HardHeld` judges
  an entry f on the state it is evaluated in, not on the walk's `blk`,
  so a reservation the walk made after it reached f can make f held
  hard. In the action properties `PriorityOrder` and `OwnTurnFirst` that
  state is the one before the step that admits e, so such a reservation
  makes f hard only where the walk passed it, and the property is
  stricter: it reports a pass the walk was allowed to make and never
  hides one. `ServedWhenFits` and `DutyAdmitted` judge the set after the
  walk, on every reservation it made: a later exempt entry's reservation
  can make f hard there, and `HardHeld` carries that to every entry
  behind f, through an entry drawing two pools to another pool, so a
  second exempt entry still waiting would be excused by a blocker the
  walk saw as paced alone. With one exempt entry no other entry is
  reserved past a paced f on its pools (`pblk` blocks the ordinary
  ones), so after the walk only that entry's reservation can make f
  hard, and it no longer waits (the comment above
  `formal/admission_waiting_set.tla:Passes` points here). The limit is
  not sound for the code; it hides several exempt entries on one pool.
  An outage's claim exempts every job whose work claims name its open row
  (`tools/agents/admission.py:outage_row`): F1156 covers Erlang's turns
  and every worker he launches for its rows, so a turn and its workers
  are exempt entries at once; and a duty's turn can wait beside them.
  Unchecked are the order among such entries and whether the second is
  held only by entries held hard. Row F1174
  (`docs/plan/followups/F1174.tsv`) removes the cells' ASSUME and closes
  this.
- **Reset tokens (now checked).**
  `formal/admission_waiting_set.tla:TokenReset` zeroes one pool's meter
  without moving the tick, window or pace line. It makes an event
  pending, so `Decide` re-judges the whole set, hopeless entries included.
  Unlike `Reset`, it retains ended runs' charges until `Read`:
  `tools/agents/dashboard_lanes.py:meter_reset` only records an event;
  `tools/agents/admission_reservations.py:Ledger.reconcile` still needs
  a covering reading or the window's end to release a charge.
  `HopelessUntilReset` and `WaitingHopelessUntilReset` require neither
  the window nor the token counter to change: the reading only grows
  until a reset, the window's or a token's. Tokens have no fairness.
  `formal/MC_admission_waiting_set_tokens.cfg` allows two tokens total,
  enough to reset both pools, over two entries in one window; this
  smaller cell avoids multiplying the full design cell's measured
  16-minute search. The turns cell allows one token over its two windows.
  The token cell checks both hopeless-until-reset properties and
  `EventuallyServed`; `tokenNoRejudge` leaves a newly fitting entry
  waiting with no event pending and breaks `EventuallyServed` when no
  later event comes. The guards and measured costs are in
  `formal/BUILD.bazel` and `formal/tlc_measured.tsv`. This supersedes the
  earlier "Hopeless, made precise" paragraph's unmodeled-token caveat.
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
- The start of queued free-pool work ("A held turn and a free pool",
  above): an entry queued by a coordinator's turn, started by the
  starter when a decision admits it, with no turn.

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
- a cancel, and a failed start;
- a recorded reset token (`tools/agents/dashboard_lanes.py:meter_reset`,
  F1057), which zeroes the meter as the window's reset does, so every
  hopeless entry on the pool is judged again.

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

## The plan

One land each, model first:

1. This model and this note (F1100).
2. Test first, the set in the reservation ledger and Decide in
   `tools/agents/admission.py`.
3. `tools/agents/deferred_launch.py` reduced to the starter and its
   views.
4. The drainer's turns and the screens moved into the set.
