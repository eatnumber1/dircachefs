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

**Work priority (F948).** Classes go (russ, 2026-11-20, "I agree",
relayed in Main message 871; `docs/plan/followups/F948.tsv`): the set is
ordered by one order of work items, russ's ranking, ties by arrival, an
unranked item last. An entry ranks by the item it serves (the row or
change its run names, whoever launched it), or better: by the best rank
of the items it unblocks, and for quota-control work the best rank
waiting. An outage puts an item at the top of the order. A change is on
its path to landing once its item has reached review (a review round
recorded for it under `docs/plan/review-findings/`, or its land in
progress; Main message 878), and its reviews, fix rounds, gate runs and
land have its rank. The pace line's exemption, until pacing is deleted,
is an open outage covering the item or that path; a change of the order,
an outage's opening or closing and a cancel pass no admission; and work
an emergency row covers bypasses admission, held by the physical limits
alone. The model states this (`formal/admission_waiting_set.tla`,
"The model" below). The code still ranks by class: where this section
says class, the model reads rank, and the slice that changes the code
follows the model.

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
A change of its claim may also lift its ceiling: an order that puts an
item it serves first makes it an outage's, up to the pool's limit
(`WorkClaimFor`). That change is an event, so the set is decided again
then too.

A reset token zeroes a pool's meter mid-window and leaves its reset time
where it was (F1057; `tools/agents/dashboard_lanes.py:meter_reset`
records one, and `tools/agents/dashboard_lanes.py:recorded_resets` reads
the records). To the set a recorded token is an event:
`formal/admission_waiting_set.tla:TokenReset` zeroes the one pool's
meter mid-window, with the tick, the window and the pace line unmoved,
and the set re-judges every entry on it, the hopeless ones included.
The window's own reset (`formal/admission_waiting_set.tla:Reset`) comes
only at tick `WindowTicks`, where it also starts the next window. "Reset
tokens" below says what the token cells check.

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
`formal/admission_waiting_set.tla:ExemptAdmitted` states the guarantee
over the set, as an action property judged at the entry's own turn in
the walk: an exempt entry that the predicate with pacing off admits
(`WorkAllowedAt(e, status, tick, FALSE)`, on the reservations the walk has
made before it) is left waiting only behind an earlier entry, on a pool
they share, that is held hard.

The trade-off: an exempt entry passes ordinary entries before it in the
order, of a better rank too, while the pace line holds them; they keep
their places and run as the line rises (`EventuallyServed`), but the
exempt entry may take the room they were pacing toward.
`PriorityOrder` and `ServedWhenFits` carry that one exception
(`formal/admission_waiting_set.tla:Passes`); `OwnTurnFirst` needs none,
since a turn and a launch of one item are exempt alike.
`paceBlocksExempt` is the walk without it, and breaks `ExemptAdmitted`.

`formal/admission_combined.tla:Paced`, as this model's design cells
instantiate it (`SetPaceGate` `"deciding"`), exempts a deciding claim of
every class from pacing. The code has the same rule except for turns,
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
The cells have deciding claims of a worse rank: in the first cell l1
serves iL, reviewed from the start and of rank 3
(`formal/MC_admission_waiting_set.tla:CellReviewed`, `CellBaseRank`), so
`ClaimFor` gives it "deciding". These cells check the design's
exemption, a change's path to landing at any rank (Main's, 2026-11-20,
row F1213, not russ's words); the gate cells check the class gate the
code keeps for turns and on the API credit ("The walk's arm").

**The code's class gate** (row F1213). The design exempts a change's
path to landing at any rank; the code keeps a class gate on that
exemption, a stopgap until F985 deletes pacing (Main 877). The gate
reads two fields of the job. Its `class` is set only when the check
names a coordinator (`--coordinator`, in
`tools/agents/admission.py:_check`): the priority table's class for
that name, else `UNKNOWN_CLASS`
(`tools/agents/priority_class.py:class_of`); a job with no coordinator
has no class. Its `job_kind` says whether it is a turn (`turn/*`).
`claim_pace_exempt` passes a deciding claim of class 1 or of no class;
`claim_week_pace_exempt` passes those and a deciding claim of any
class that is not a turn. Each pool picks its gate: the API credit
asks `claim_pace_exempt` (`credit_pace_refusal`, through
`pace_exempt`), every other pool `claim_week_pace_exempt`
(`pace_refusal`, through `week_pace_exempt`), and the walk does the
same (`_passes_pace_hold`).

Three models check the gate (F1213), each in an arm below: the
grant-pace model on the credit ("The credit's arm"), whose cells
`tools/agents/admission_test.py`'s `CreditPaceTest` names; the combined
model on one pool of either kind ("The combined model's arm"); and this
model in its walk, in gate cells of their own ("The walk's arm"). This
model's other cells keep the design's gate, and its `Exempt` the path
at any rank, as it does an outage's work.

The gate cells model the stopgap, not the goal (Main's, 2026-11-22, row
F1213, not russ's words): the code's gate converges to the design's
`Exempt` or is deleted with pacing under F985, and the gate cells go
with it. The design's cells keep exempting
the path at any rank beside them, so the gate cells show where the code
departs from the design. If F985 removes the week pools' pacing first,
the other pools' arm goes with it.

**The credit's arm** (F1213). `formal/admission_grant_pace.tla`, the
credit's pace line, gains the gate as `PaceGate`: `"deciding"`, the
design's, passes every deciding claim, as its first cells keep;
`"credit"`, the code's (`tools/agents/admission.py:claim_pace_exempt`),
passes a deciding claim of class 1 (`ClassOne`) or of no class
(`Classless`). The cell `formal/MC_admission_grant_pace_class_gate.cfg`
has three deciding coordinators of two turns each: c1's launches of
class 2, c2's launches of no class and c3's turns of class 1.
`CreditClassHeld` says a claim of class 2 or worse is admitted only under
the line from the last reading, and `CreditClassPasses` that a deciding
claim of class 1 or of no class that fits under the target is admitted.
The cell and its two known bugs came first, naming those properties
before the model commit defined them, so their red is a build failure
(TLC's exit status 151), not a failed property. The red is at 196a9a153
(kept as `refs/keep/f1213-grant-196a9a153`) and the green runs at
69c25169c (kept as `refs/keep/f1213-grant-69c25169c`), whose trees are the
branch's tests and model commits'; each capture's `code:` line says so. The
red:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_grant_pace_red.log
Error: The invariant CreditClassPasses specified in the configuration file
is not defined in the specification.
Finished in 00s at (2026-11-23 04:14:30)
tlc_test: TLC exited with status 151
```

The cell passes, at two turns each, 250,038 distinct states:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_grant_pace_green.log
1530013 states generated, 250038 distinct states found, 0 states left on queue.
```

Another run took longer: at 73412737b (kept as
`refs/keep/f1213-grant-73412737b`), the model commit on a tests commit whose
cell had timeout `"long"`, in `captures/f1213_grant_pace_loaded.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_grant_pace_loaded.log
Finished in 13min 38s at (2026-11-23 04:04:26)
```

So the cell's timeout is `"eternal"`, and `formal/tlc_measured.tsv` records
that run. Its tier is `"large"` (`docs/rules/style/test-tiers.md`, the tier
from the measured duration): presubmit does not run it, and CI's large and
enormous job, which is paused (F392), would. Until CI resumes, its author runs
the cell and its reviewers judge it from these captures; no gate runs it.

`week_gate` (`formal/known_bugs/admission_grant_pace_week_gate.cfg`) puts
the week pools' gate (`claim_week_pace_exempt`) on the credit: it passes
c1's deciding launch of class 2 at tick 0, when the line is 0.
`class_one_only` paces the no-class case and holds c2's deciding launch
under the line. Each is caught:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_grant_pace_green.log
tlc_test: PASS: found the expected violation: Invariant CreditClassHeld is violated
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_grant_pace_green.log
tlc_test: PASS: found the expected violation: Invariant CreditClassPasses is violated
```

The same command ran the grant-pace model's first cell and its two known
bugs, under the design's gate `"deciding"`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_grant_pace_green.log
Executed 6 out of 6 tests: 6 tests pass.
```

`tools/agents/admission_test.py`'s `CreditPaceTest` checks the same gate
in the code: `test_a_deciding_review_of_class_1_is_not_paced` matches the
cell, and `test_the_week_pools_stopgap_leaves_the_credit_line`
`week_gate`.

**The combined model's arm** (F1213). `formal/admission_combined.tla`,
one pool's model, gains the gate as `PaceGate`, with the sets
`ClassOne`, `Classless` and `Launches` of coordinators (a coordinator's
jobs are of one class and one kind) and `CreditPool`, whether its pool
is the API credit. `"deciding"`, the design's, passes every deciding
claim, as the existing cells and the waiting-set model's design cells
keep;
`"code"`, the code's, passes a deciding claim of class 1 or of no class
on the credit (`tools/agents/admission.py:claim_pace_exempt`) and also a
deciding launch of any class elsewhere (`claim_week_pace_exempt`).
`Paced` asks it of a deciding claim only. No turn of this model carries
a deciding claim, so the properties judge the gate as predicates, for
every coordinator: `WeekGateHeld` and `CreditGateHeld`, a deciding claim
the pool's gate does not pass is admitted only under the pace line;
`WeekGatePasses` and `CreditGatePasses`, one it passes is admitted where
every other term admits it; `UndecidedHeld`, on either pool, a claim
that does not decide is admitted only under the pace line.

`formal/MC_admission_combined_class_gate.cfg`, off the credit, has four
coordinators of one turn each: c1's turns of class 2, c2's launches of
class 2, c3's turns of class 1 and c4's turns of no class.
`formal/MC_admission_combined_class_gate_credit.cfg`, on the credit, has
three: c1's launches of class 2, c2's turns of no class and c3's turns
of class 1. Each holds the base cell's other properties too. The known bug
`turns_passed` passes a turn of any class off the credit and breaks
`WeekGateHeld`; `week_on_credit` puts the other pools' gate on the credit
and breaks `CreditGateHeld`.

The cells and the known bugs came first, naming the properties before
the model commit defined them, so their red is TLC's exit status 151.
The red is at d99c732f5 (`refs/keep/f1213-combined-tests-d99c732f5`), in
`captures/f1213_combined_red.log`; the base cell passes there:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_combined_red.log
Error: The invariant WeekGateHeld specified in the configuration file
is not defined in the specification.
Finished in 00s at (2026-11-23 10:17:33)
tlc_test: TLC exited with status 151
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_combined_red.log
Executed 4 out of 5 tests: 1 test passes and 4 fail locally.
```

At ef1a3cec2 (`refs/keep/f1213-combined-model-ef1a3cec2`), every
combined and waiting-set cell and known bug passes, in
`captures/f1213_combined_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_combined_green.log
//formal:admission_combined_class_gate_credit_test                       PASSED in 8.5s
//formal:admission_combined_class_gate_test                              PASSED in 31.7s
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_combined_green.log
Executed 59 out of 59 tests: 59 tests pass.
```

Each branch of the code's gate has a mutant on ef1a3cec2 that a combined
cell catches, each captured in `captures/f1213_combined_mutant_NAME.log`;
the design's arm has one too, kept at fd46006a4 (its parent ef1a3cec2, as
every mutant's), that only the waiting-set cells catch (last row):

| NAME | Kept as | The mutant | Caught by |
|---|---|---|---|
| `turns_passed_gated` | `refs/keep/f1213-combined-mutant-5c8bc2e67` | `"turnsPassed"` off the credit keeps the gate | `turns_passed` finds no violation |
| `credit_passes_launches` | `refs/keep/f1213-combined-mutant-6d7cd2b5c` | the credit's gate passes a launch of class 2 | `CreditGateHeld` |
| `credit_drops_classless` | `refs/keep/f1213-combined-mutant-f233b8999` | the credit's gate paces a job of no class | `CreditGatePasses` |
| `credit_drops_class_one` | `refs/keep/f1213-combined-mutant-37dfb6f3e` | the credit's gate paces a job of class 1 | `CreditGatePasses` |
| `week_drops_launches` | `refs/keep/f1213-combined-mutant-f28d35a98` | the other pools' gate paces a launch of class 2 | `WeekGatePasses` |
| `week_drops_class_one` | `refs/keep/f1213-combined-mutant-72cd9facc` | the other pools' gate paces a turn of class 1 | `WeekGatePasses` |
| `week_drops_classless` | `refs/keep/f1213-combined-mutant-98a0a5a63` | the other pools' gate paces a turn of no class | `WeekGatePasses` |
| `gate_any_kind` | `refs/keep/f1213-combined-mutant-0d7009945` | `Paced` asks the gate of a claim that does not decide | `UndecidedHeld`, in both cells |
| `design_gate` | `refs/keep/f1213-combined-mutant-fd46006a4` | the design's gate `"deciding"` passes only class 1, no class and launches | `ExemptAdmitted`, in six waiting-set cells |

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_combined_mutant_turns_passed_gated.log
tlc_test: FAIL: expected TLC to report a violation (exit status 12 or 13), got 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_combined_mutant_credit_passes_launches.log
Error: Invariant CreditGateHeld is violated by the initial state:
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_combined_mutant_credit_drops_classless.log
Error: Invariant CreditGatePasses is violated by the initial state:
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_combined_mutant_credit_drops_class_one.log
Error: Invariant CreditGatePasses is violated by the initial state:
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_combined_mutant_week_drops_launches.log
Error: Invariant WeekGatePasses is violated by the initial state:
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_combined_mutant_week_drops_class_one.log
Error: Invariant WeekGatePasses is violated by the initial state:
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_combined_mutant_week_drops_classless.log
Error: Invariant WeekGatePasses is violated by the initial state:
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_combined_mutant_gate_any_kind.log
Error: Invariant UndecidedHeld is violated by the initial state:
```

`design_gate` ran over all 59 targets. No combined cell catches it: no
turn of the combined model carries a deciding claim, and the gate's
properties, which judge one as a predicate, are checked only with the
code's gate or a known bug's, so no combined property states the
design's arm. The waiting-set cells check it, through `ExemptAdmitted`:
the design cells keep the class sets empty, so the mutant paced every
deciding entry there:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_combined_mutant_design_gate.log
Error: Action property ExemptAdmitted is violated.
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_combined_mutant_design_gate.log
Executed 59 out of 59 tests: 53 tests pass and 6 fail locally.
```

`OrdinaryUnderTargetAndPace` asks for the pace line only where `Paced`
holds, so it cannot catch a mistake in `Paced`; `UndecidedHeld` states
the line without it.

**The walk's arm** (F1213). This model takes the gate from three
definitions a configuration may override, as `formal/gate.tla` takes its
knobs (`formal/admission_waiting_set.tla:SetPaceGate`, `CreditPools`,
`NoCoordinator`). Their defaults are the design's, so every other cell
is unchanged. `SetPaceGate` is the gate as the combined model's
`PassesGate` takes it; `CreditPools` are the pools that are the API
credit; `NoCoordinator` are the entries whose check names no
coordinator, so they have no class. Every other entry has its
launcher's class (`NameClass(Owner[e])`, where `DefaultClass` stands for
`UNKNOWN_CLASS`). The instance of the combined model takes the gate on
each pool, so an entry's own pace line asks it. The walk's bar takes
`pblk` only on the pools the entry is not exempt on (`ExemptOn`): an
entry an outage serves is exempt on every pool, as `_passes_pace_hold`
passes an outage's job before it asks a gate, and a path entry where the
pool's gate passes its deciding claim.

Five properties state the code's gate from the entry's class, kind and
pool, not through `SetPaceGate` or `ExemptOn`: `SetWeekGateHeld` and
`SetCreditGateHeld`, a deciding entry the gate fails on a pool that a
paced entry before it holds (`pblk`) waits; `SetWeekGatePasses` and
`SetCreditGatePasses`, one the gate passes on every pool it draws is
admitted where nothing holds it hard and the predicate with pacing off
admits it; `SetGatePerPool`, the gate judged on each pool alone, as
`_passes_pace_hold` asks one pool's rule: a deciding entry the gate
passes on every pool in `pblk` it draws is admitted where nothing holds
it hard and the predicate admits it, whatever the gate says of its
other pools. Only the outage cell checks `ExemptAdmitted`, which is the
design's: in the others the code's gate holds a path entry the design
passes.

Four cells share one shape in `formal/MC_admission_waiting_set_gate.tla`:
p1, ordinary, of rank 1 and cost 2, and e1 and e2, on their paths to
landing, of rank 2 and cost 1, on one chained pool, pX, with a target of
2. The pace line holds p1 at both ticks. At tick 1 the line alone would
let e1 or e2 in, so only p1's hold on the walk keeps one the gate fails
waiting. Each configuration picks the rest:

| Cell | Credit | e1 | e2 |
|---|---|---|---|
| `MC_admission_waiting_set_gate_week.cfg` | no | turn, class 2, waits | launch, class 2, passes |
| `MC_admission_waiting_set_gate_week_classes.cfg` | no | turn, class 1, passes | turn, no class, passes |
| `MC_admission_waiting_set_gate_credit.cfg` | yes | launch, class 2, waits | turn, class 1, passes |
| `MC_admission_waiting_set_gate_credit_classless.cfg` | yes | turn, class 2, waits | launch, no class, passes |

Two more cells of the module reach the branches these four cannot. In
`MC_admission_waiting_set_gate_two_pools.cfg` p1 draws pW, a chained
week pool, and e1, a deciding launch of class 2, draws pW and pC, the
API credit, which no chain draws: the gate passes e1 on pW and fails it
on pC, where nothing holds it, so e1 is admitted (`SetGatePerPool`); e2,
a deciding turn of class 2 on pW, waits. In
`MC_admission_waiting_set_gate_outage.cfg`, on pX as the credit, an
open outage covers i1. p1, a turn that dispatches workers for i1
(`UnlocksOf`), ranks 0 with it but is not exempt, so the pace line holds
it; e1, a turn of class 2 that serves i1, is the outage's, and passes
p1's hold though the gate would fail it as a deciding claim
(`ExemptAdmitted`); e2, a deciding turn of class 1, passes too.

The known bug `gate_turns_passed`, the week cell with `SetPaceGate`
`"turnsPassed"`, breaks `SetWeekGateHeld`; `gate_week_on_credit`, the
credit cell with `"week"`, breaks `SetCreditGateHeld`.

The four cells and the known bugs came first; the module of the cells'
values (`formal/MC_admission_waiting_set_gate.tla`) came with the model,
as `test_first` counts only a model's `.cfg` files as tests, so their
red is a build that misses that module. The red is at c8799e351
(`refs/keep/f1213-walk-tests-c8799e351`), in
`captures/f1213_walk_red.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_red.log
ERROR: /home/russ/Sources/dircachefs/lanes/lane-180/formal/BUILD.bazel:1119:9: RunfilesTree formal/admission_waiting_set_gate_credit_test.sh.runfiles failed: missing input file '//formal:MC_admission_waiting_set_gate.tla'
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_red.log
Executed 0 out of 6 tests: 1 fails to build and 5 were skipped.
```

At the model, 3090270a3, all 65 targets that then existed pass, run at
e93faf5f3 (`refs/keep/f1213-walk-model-e93faf5f3`), whose tree,
fc792e88e7ec, is 3090270a3's, in `captures/f1213_walk_green_arm.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_green_arm.log
Executed 65 out of 65 tests: 65 tests pass.
```

The two-pool and outage cells came after the model, at 25356a00b
(`refs/keep/f1213-walk-tests2-25356a00b`): their values were not there
yet, so TLC refused both on the undefined identifiers, in
`captures/f1213_walk_red_cells.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_red_cells.log
Error: The configuration file substitutes for Kind with the undefined identifier CellKindOutage.
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_red_cells.log
Error: The configuration file substitutes for ConcOf with the undefined identifier CellConcTwo.
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_red_cells.log
Executed 2 out of 2 tests: 2 fail locally.
```

At aeeab48b0 (`refs/keep/f1213-walk-header-aeeab48b0`), after the
model and the module's header, every combined and waiting-set cell and
known bug passes, the design's cells with the design's gate, in
`captures/f1213_walk_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_green.log
//formal:admission_waiting_set_gate_credit_classless_test                PASSED in 6.7s
//formal:admission_waiting_set_gate_credit_test                          PASSED in 9.0s
//formal:admission_waiting_set_gate_outage_test                          PASSED in 4.8s
//formal:admission_waiting_set_gate_two_pools_test                       PASSED in 6.8s
//formal:admission_waiting_set_gate_week_classes_test                    PASSED in 5.4s
//formal:admission_waiting_set_gate_week_test                            PASSED in 6.8s
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_green.log
Executed 67 out of 67 tests: 67 tests pass.
```

Each branch the walk adds has a mutant that a gate cell catches,
captured in `captures/f1213_walk_mutant_NAME.log`. The first six sit on
5a982ab00 (`refs/keep/f1213-walk-model-5a982ab00`), an earlier commit
of the model whose tree, fc792e88e7ec, is 3090270a3's, and ran over the
four cells; the last two sit on e4bda1998
(`refs/keep/f1213-walk-model2-e4bda1998`), whose tree, 18a9774ce166,
is 1567d8b3e's, and ran over all six. The two
gate selectors that are not the code's, `"turnsPassed"` and `"week"` in
`PassesGate`, are covered by the two known bugs above, not by mutants:

| NAME | Kept as | The mutant | Caught by |
|---|---|---|---|
| `bar_ignores_gate` | `refs/keep/f1213-walk-mutant-f8fb9703b` | `ExemptOn` is `Exempt`: the bar passes every path entry | `SetWeekGateHeld`, `SetCreditGateHeld` |
| `bar_holds_path` | `refs/keep/f1213-walk-mutant-def4031e3` | `ExemptOn` holds every path entry | `SetWeekGatePasses`, `SetCreditGatePasses` |
| `no_launches` | `refs/keep/f1213-walk-mutant-ed0a6f715` | the instance's `Launches` is empty | `SetWeekGatePasses` |
| `no_class_one` | `refs/keep/f1213-walk-mutant-7e3aa3a7d` | the instance's `ClassOne` is empty | `SetWeekGatePasses`, `SetCreditGatePasses` |
| `no_classless` | `refs/keep/f1213-walk-mutant-3f472c2f5` | the instance's `Classless` is empty | `SetWeekGatePasses`, `SetCreditGatePasses` |
| `no_credit` | `refs/keep/f1213-walk-mutant-0951688ce` | the instance's `CreditPool` is `FALSE` | `SetCreditGateHeld` |
| `bar_all_pools` | `refs/keep/f1213-walk-mutant-01a1b78eb` | the bar takes all of `pblk` unless `ExemptOn` holds on every pool the entry draws | `SetGatePerPool` (two_pools) |
| `no_outage_clause` | `refs/keep/f1213-walk-mutant-c1fb4823c` | `ExemptOn` without `ClaimFor(e) # "deciding"`: an outage's entry only where the gate passes it | `ExemptAdmitted` (outage) |

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_mutant_bar_ignores_gate.log
Error: Action property SetWeekGateHeld is violated.
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_mutant_bar_holds_path.log
Error: Action property SetWeekGatePasses is violated.
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_mutant_no_launches.log
Error: Action property SetWeekGatePasses is violated.
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_mutant_no_class_one.log
Error: Action property SetCreditGatePasses is violated.
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_mutant_no_classless.log
Error: Action property SetCreditGatePasses is violated.
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_mutant_no_credit.log
Error: Action property SetCreditGateHeld is violated.
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_mutant_bar_all_pools.log
Error: Action property SetGatePerPool is violated.
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_mutant_no_outage_clause.log
Error: Action property ExemptAdmitted is violated.
```

The four one-pool cells reach neither of the last two branches. Each
entry there draws one pool, so judging it on all its pools is judging it
on that one. And `ExemptOn`'s inner disjunct,
`ClaimFor(e) # "deciding"`, which keeps an outage's entry exempt on
every pool, matters
only where an outage's entry walks after a paced entry: an outage's
entry ranks 0, so a pool reaches `pblk` before it only through a paced
entry of rank 0 that is not exempt, one that unblocks the outage's item
(`UnlocksOf`) or quota-control work (`QuotaControl`). In the four cells
`Covers` (so `eff`), `CellUnlocks`, `CellQuotaControl` and
`CellEmergency` are empty; the outage cell sets `Covers` and `UnlocksOf`.
With the design's gate the disjunct changes nothing either, so the same
mutant on e93faf5f3 (`refs/keep/f1213-walk-model-e93faf5f3`, of
3090270a3's tree), kept as `refs/keep/f1213-walk-mutant-67c1e3566`,
passes every target there was before the outage cell, in
`captures/f1213_walk_mutant_no_outage_clause_before.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1213_walk_mutant_no_outage_clause_before.log
Executed 65 out of 65 tests: 65 tests pass.
```

The reservation is made before the start. An admitted job that has not
started yet already holds its charge and its slot, so the next walk
counts it: that is what `CLAIM_SECONDS` approximated, and why it goes
(for the set's entries in plan item 3, and with the records' retry in
plan item 5; "What deferred_launch.py becomes", below).
A start that fails or crashes releases the reservation, as the ledger
releases any other (`formal/admission_reservation_release.tla`), and that
release is an event. Running work is never displaced.

**The events.** A request; a run's end (a slot frees); a meter reading
(a lag passes and held charges are released,
`tools/agents/admission_reservations.py:Ledger.reconcile`, and the pace
line has risen); the pool's reset; a recorded reset token (it zeroes
one pool's meter mid-window, "Hopeless, made precise"); a failed start;
a cancel; a message that joins a waiting turn; a change of the order
(an outage opened or closed, a re-rank: `SetOrder`, `ReRank`, `Close`);
a review round recorded for a step (`ReachReview`), which puts its later
runs on its path to landing. Never a timer.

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
test is added. The model: `Message` joins a sender's item to a waiting
turn and keeps its arrival; the entry then serves its own item and every
item whose message joined it (`formal/admission_waiting_set.tla:Served`,
from `ItemOf` and `sent`), and its rank, its exemption and its claim are
judged over that set in whatever order is set later, so a re-rank of
either item moves the turn. Keeping one item, overwritten only when the
message's item ranked better on arrival, lost the turn's own item: with
iX re-rankable in the held turn's cell
(`formal/MC_admission_waiting_set_turns_rerank.cfg`), putting iX first
after a message about iR left the turn at iR's rank, and
`RankFromWork` failed. `formal/admission_waiting_set.tla:InheritsBetterClass`
says the entry is never in a worse class than a sender that joined it;
`keepClass` judges the entry by its own item alone and breaks it.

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

**What OwnTurnFirst guarantees** (F1083). Per work item: no launch that
serves an item is admitted while a turn that serves it too (its own
item, or one whose message joined it), ranked no worse and asked before
it on a pool they share, waits and could be served before the reset.
There is no exception for exempt work: the exemption is the item's, so
a turn and a launch of one item are exempt alike. A coordinator whose
turn and launches serve one item gets F1083's order from the set: its
waiting turn comes before the launches it asks for after it. That needs
the turn to be in the set: today a drainer's refused turn is in none,
and the new launch is admitted past it. For a coordinator whose turn
and workers serve different items the property says less: each worker
ranks by its own item, so a worker of a better-ranked item comes before
the coordinator's next turn in the order and may take the pool it waits
for. F1083 is then not given by the order, and no property of this
model claims it.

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
- An entry serves the item it asked for (`ItemOf`) and, if it is a
  waiting turn, every item whose message joined it (`Message`, `sent`):
  `WorkServed`, which the properties judge it by whatever the order was
  when the message came. The walk judges it by `Served`, the same set
  except in `keepClass`. Its rank (`RankOf`) is
  the best of the items it serves, the items it unblocks (`UnlocksOf`) and, for
  quota-control work (`QuotaControl`), the items waiting; an item in
  the order's top set ranks 0, else `BaseRank`. `top` is the order as
  russ and Main set it (`Covers` at the start, then `ReRank` and
  `Close`), `eff` the order the walk uses; in the design they are one.
  `rev` holds the items that have reached review (`Reviewed` at the
  start, then `ReachReview`); `OnPath` is an entry whose item is in it.
  `Owner` (the launcher's name) is read only by the free-pool work a
  coordinator queued and by the `launcherClass` control.

F1100 leaves `formal/admission_combined.tla` unchanged; F1213 later gives
it `PaceGate` and its sets, which this model's instance takes from
definitions a configuration may override, the design's gate unless a
gate cell sets another ("The walk's arm").

The walk is one ledger transaction. The model takes it one entry per
step (`WalkStep`) and lets no other action in until it ends, which is
the same as one atomic step.

**The cell** (`formal/MC_admission_waiting_set.tla`). Coordinator c1, in
no list of the class table (the default, 3), launches a turn t1, a
launch l1 and a screen s1; c2 (class 1) launches l2, which draws both
pools. t1 serves iT, the quota-control row an open outage covers (so it
is quota-control work, ranked first and exempt); l1 serves change iL,
on its path to landing (exempt, rank 3); l2 serves iR (rank 1), s1 iS
(rank 3). So two exempt entries share pA, and the launcher's
class and the item's rank disagree. The turn asks with the drainer's
priority 3, the others with 1. Pool pA is chained, one slot, a target
of 2 under a limit of 3; pB is a pool no chain draws (the screen rule:
one job), target and limit 2. Two windows of two ticks: pA's pace line
is 0, 1 and 2. Costs: l1 2, the others 1; spend: s1 0, the others 1.
Any entry may ask at any time, in any order, and be cancelled while it
waits; any reserved entry may fail to start. No free pool, no queued
work, no messages, no change of the order and no emergency.
`CellCoversNone` and `CellReviewedNone` take the exemptions away, for
the controls whose bug an exemption would hide; `CellItemOfShared` has
l1 serve t1's item, for the controls whose bug is a launch passing the
turn of its own item.

**The held turn's cell** (`formal/MC_admission_waiting_set_turns.tla`).
Coordinator c1 launches a turn t1 on pA, serving iX (rank 5) and
unblocking iF (rank 2), and has queued a launch f1 for iF on the free
pool pF (one slot, no meter); c2 launches l2 on pA for iR (rank 1), and
a message about iR may join t1. Nothing is covered. pA is as in the
first cell; every cost and spend is 1. iR may reach review once l2 has
run (`ReachReview`); `CellReviewedR` has it there from the start, so l2
is exempt, and once the message joins iR to t1, l2 is an exempt launch
of an item t1 serves (`formal/MC_admission_waiting_set_turns_exempt.cfg`,
the design with every property). `CellReRankableX` lets russ or Main put
t1's own item iX first and take it back, before or after the message
(`formal/MC_admission_waiting_set_turns_rerank.cfg`, the design with
`TopServed` and `ArrivalsDistinct` as well). Changes of the order come
without fairness, and each starts a walk, during which no time passes;
an endless run of them would hold a paced entry at the window's first
tick for ever. So, as in the order's cell, `TopServed` is the only
liveness property this cell checks; the turns cell checks
`EventuallyServed` and `PassedServedAtReset` with the order fixed.

**The order's cell** (`formal/MC_admission_waiting_set_order.tla`). x,
recurring, serves iA (rank 1); y serves iB (rank 2), which russ or Main
may put first and take back (`ReRank`, `Close`); rr is the order's own
job (rank 3), which only `queuedReRank` sends through the set, and which
neither fails to start nor is cancelled. All share one pool.

**Arrivals** (`formal/MC_admission_waiting_set_repeat.tla`). An entry's
arrival is its place among the waiting entries in the order of their
requests: on each arrival (`Request`, and the order's own job in
`queuedReRank`'s `SetOrder`) the entry takes the last place and the
others keep their order, numbered from 1
(`formal/admission_waiting_set.tla:Arrive`); an entry that has left the
set keeps its number until the next arrival renumbers it to 0. A
counter that stopped at the number of entries plus one gave recurring
work the same arrival again and again: in this cell two
streams a and b, both of rank 1, ask again each time they are done on
one pool's one slot, and once the counter stopped, a's arrival was b's
and the walk's order (`Sorted`) had no first entry. The pool is free, so
no pace line holds a stream: a paced one would wait for ever at the
window's first tick while the other cancels and asks again without end,
since each request starts a walk. The cell checks `ArrivalsDistinct`
with `PriorityOrder` and `EventuallyServed`.

**The emergency's cell** (`formal/MC_admission_waiting_set_emergency.tla`).
e1 serves iE, which an open emergency row covers; w1 serves iW. The cell
is run `deadlocked`: no request and no event makes admission decide.

**Reset tokens** (`formal/MC_admission_waiting_set_tokens.tla`).
`formal/admission_waiting_set.tla:TokenReset` zeroes one pool's meter
without moving the tick, window or pace line. It makes an event
pending, so `Decide` re-judges the whole set, hopeless entries included.
Unlike `Reset`, it keeps ended runs' charges until `Read`:
`tools/agents/dashboard_lanes.py:meter_reset` only records an event;
`tools/agents/admission_reservations.py:Ledger.reconcile` still needs
a covering reading or the window's end to release a charge.
`HopelessUntilReset` and `WaitingHopelessUntilReset` require neither
the window nor the token counter to change: the reading only grows
until a reset, the window's or a token's. Tokens have no fairness.
`formal/MC_admission_waiting_set_tokens.cfg` allows two tokens total,
enough to reset both pools, over two entries in one window; this
smaller cell avoids multiplying the design cell's search, measured at
11 min 53 s with one worker. The turns cell allows one token over its
two windows. The token cell checks both hopeless-until-reset properties
and `EventuallyServed`; `tokenNoRejudge` leaves a newly fitting entry
waiting with no event pending and breaks `EventuallyServed` when no
later event comes. The guards and measured costs are in
`formal/BUILD.bazel` and `formal/tlc_measured.tsv`.

**A job of two models.** An orchestrator job asks admission about its
worker's model and its review's (`tools/agents/foreman.py:admission_refusal`),
and is one entry of the set, admitted all at once (Main's, 2026-11-22, row
F1100, not russ's words). An entry draws a set of pools (`PoolsOf`) and is
admitted only when every one allows it (`AllowedBy`), so a two-model job is
one entry whose pools are both models' pools. Its cost is per pool: the code
prices each pool by its own bound (`tools/agents/admission.py:_price_pool`),
so a job of two models charges each pool its model's bound. The model's
`CostOf` and `SpendOf` map an entry to a cost per pool; `P` charges each pool
its own (`Cost <- Price(e, p)`, which is `CostOf[e][p]` in the design), and
`NoOverAdmission` sums the true cost per pool (`SumOver(S, p)`). The spend's
per-pool form is checked against the cost by the assumption that
`SpendOf[e][p] <= CostOf[e][p]` on every pool.

`CellCostByPool` in `formal/MC_admission_waiting_set_tokens.tla` costs the
large entry 3 on pA and 1 on pB. The known bug `onePrice`
(`formal/known_bugs/admission_waiting_set_one_price.cfg`) charges every pool
the cost of the cheapest pool the entry draws (of its `PoolsOf`), as one
cost per entry would. Both cells' cfgs came first, naming `CellCostByPool`
before the model commit defined it, so their red is that missing symbol, a
build failure (TLC's exit status 151), not a failed property. The red is
at 4ec5f6337 (kept as `refs/keep/f1100-cost-by-pool-4ec5f6337`) and the
green runs at fadda2f80 (kept as `refs/keep/f1100-cost-by-pool-fadda2f80`);
each capture's `code:` line says so. The red:

```capture=docs/plan/notes/f1100-waiting-set/captures/cost_by_pool_red.log
Error: The configuration file substitutes for CostOf with the undefined identifier CellCostByPool.
Finished in 01s at (2026-11-22 23:17:28)
tlc_test: TLC exited with status 151
```

With a cost per pool the cell passes; its final count:

```capture=docs/plan/notes/f1100-waiting-set/captures/cost_by_pool_green.log
2859 states generated, 965 distinct states found, 0 states left on queue.
```

`onePrice` is caught, which shows that the cell pins per-pool pricing:
with the small run's charge still held on pA, it lets the large launch in
there at one point, where it costs three, past pA's cap of 3. The
counterexample ends:

```capture=docs/plan/notes/f1100-waiting-set/captures/cost_by_pool_green.log
/\ status = [small |-> "ended", large |-> "reserved"]
```

At two points on pA the large launch would fit (1 + 2), and `onePrice`
would go unseen; so the cell costs it three. The same command ran the 12
waiting-set cells and their 24 known bugs, `onePrice` included (the
targets are on the capture's `command:` line):

```capture=docs/plan/notes/f1100-waiting-set/captures/cost_by_pool_green.log
Executed 36 out of 36 tests: 36 tests pass.
```

The code takes a job of two models as one entry since plan item 3's slice
A1: `check --model` may be repeated (a model named twice is one), the job
draws every pool any of its models draws, and a pool is charged its bound
once per model that draws it (`tools/agents/admission.py:_price_pool`, by
the job's `draws`); `--cost-bound-points` is the whole job's bound,
charged once on every pool. Every model's no-answer refusals are judged
before any model's mark, so a mark on one model never makes a job wait
whose other model has no answer (Main's ruling, 2026-11-22, not russ's
words); marks that cannot be read are one no-answer, said once. The
reasons of a waiting entry whose models are all marked are joined into
one line. The job's owner is its sorted models and its provider identity
the sorted set of its models' providers, at the check and when its
waiting entry is judged again.
`tools/agents/admission_reservations_test.py:TwoModelJobTest` mirrors
`CellCostByPool`, with pool pa's bound 3 and pb's 1, and charges pa for
two models and pb for one in one reservation, which one price per job
(`onePrice`) or a check per model does not. It also pins each rule
above: a no-answer beside a mark, in either order, is no answer; marks
that cannot be read are said once; a model named twice is charged once,
at a check and at a join; a waiting entry's reason is one line; and the
owner and provider are the same whatever the models' order, at the check
and when the entry is judged again. Its red is at the tests commit
6e7dc44b6 (kept as `refs/keep/f1100-a1-tests-6e7dc44b6`), where `check`
took one model, the last:

```capture=docs/plan/notes/f1100-waiting-set/captures/a1_red.log
    self.assertEqual(self.charges(), {"pa": 4, "pb": 1})
AssertionError: {'pb': 1} != {'pa': 4, 'pb': 1}
```

The tests on the fix with five of its branches reverted, at 3bba6b97c
(kept as `refs/keep/f1100-a1-mutants-3bba6b97c`), fail on each: without
the stop at the first marks that cannot be read the check crashes; one
line per reason splits the waiting entry's reason; the stored check
parsed again without the dedupe charges a model named twice twice; an
owner in the models' order is another work's; and a judged-again entry
whose provider is its first model's (the first model named) loses the
job's identity:

```capture=docs/plan/notes/f1100-waiting-set/captures/a1_mutant_red.log
UnboundLocalError: cannot access local variable 'why' where it is not associated with a value
```

```capture=docs/plan/notes/f1100-waiting-set/captures/a1_mutant_red.log
    self.assertEqual(self.charges(), {"pa": 3})
AssertionError: {'pa': 6} != {'pa': 3}
```

```capture=docs/plan/notes/f1100-waiting-set/captures/a1_mutant_red.log
    self.assertEqual(context["provider"], "pa,pb")
AssertionError: 'pb' != 'pa,pb'
```

Its green is at 186321c68 (kept as `refs/keep/f1100-a1-fix-186321c68`),
with `admission_test`, `foreman_test` and `deferred_launch_test`:

```capture=docs/plan/notes/f1100-waiting-set/captures/a1_green.log
Executed 4 out of 4 tests: 4 tests pass.
```

A waiting launch keeps its launch object since plan item 3's slice A2:
`check --join-set --launch JSON` stores, on the waiting entry and beside
its argv, not in it (in either form, `--launch JSON` or `--launch=JSON`),
what a `deferred_launch.py` record holds that the ledger does not (argv,
cwd, notify, env, step, parent and sources), and the reservation that
admits the entry keeps it, for the starter of "What deferred_launch.py
becomes" below. A `--launch` without `--join-set`, or one that is no
launch object (`null` included), exits 3 and writes nothing.
`tools/agents/admission_reservations.py:check_launch` refuses any other
shape, on the entry and on the reservation, and only a launch may carry
one. The env may name only `LAUNCH_ENV`, the five names of
`deferred_launch.py`'s `LAUNCHER_ENV`: they are repeated, since
`deferred_launch.py` imports `admission_reservations.py`, and a test pins
the two equal and none of them a credential's. `DCFS_DISPATCHER_STATE`
must be an absolute path and `DCFS_WORK_CLAIMS` JSON, since the started
run reads them. The session UUID in `DCFS_DISPATCHER` may be kept there:
it grants nothing by itself, it is already kept under `~/.cache`, and the
ledger is a local file on the same machine (Main's, 2026-11-22, row
F1100, not russ's words). `formal/admission_waiting_set.tla:Request`
joins only an absent entry, so the model has no rejoin of a launch; the
code refuses one that would drop its launch object (exit 3, naming the
entry), a turn's join under a waiting launch's id included, so code and
model agree (Main's, 2026-11-22, row F1100, not russ's words).
`admission_reservations_test.py:LaunchTest` pins each of these. Its red
is at the tests commit a9874df1c (kept as
`refs/keep/f1100-a2-tests-a9874df1c`), where `Ledger.join` takes no
launch and `check` no `--launch`:

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_red.log
    ledger.join("a", "owner", kind, ["one"],
TypeError: Ledger.join() got an unexpected keyword argument 'launch'
```

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_red.log
    names = admission_reservations.LAUNCH_ENV
            ^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^
AttributeError: module 'admission_reservations' has no attribute 'LAUNCH_ENV'
```

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_red.log
FAILED (errors=38)
```

The tests on the fix with fourteen of its branches reverted, at 671aa463f
(kept as `refs/keep/f1100-a2-mutants-671aa463f`), fail on each: a
reservation that does not copy the entry's launch has none, and a
stored check that keeps `--launch=JSON` carries it in its argv;

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_mutant_red.log
ERROR: test_a_joined_launch_is_kept_on_its_entry_and_its_reservation (__main__.LaunchTest.test_a_joined_launch_is_kept_on_its_entry_and_its_reservation) (sources={'pa/worker': 'chain'})
```

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_mutant_red.log
FAIL: test_a_check_joins_its_launch_and_does_not_store_it_in_argv (__main__.LaunchTest.test_a_check_joins_its_launch_and_does_not_store_it_in_argv) (flags='--launch=')
```

without the kind checks a turn's entry, a turn's reservation and a
reservation of no kind keep a launch; without the rejoin refusal a rejoin
drops it;

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_mutant_red.log
FAIL: test_an_invalid_launch_is_refused (__main__.LaunchTest.test_an_invalid_launch_is_refused)
```

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_mutant_red.log
FAIL: test_a_reservation_with_an_invalid_launch_is_refused (__main__.LaunchTest.test_a_reservation_with_an_invalid_launch_is_refused) (spoil='turn')
```

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_mutant_red.log
FAIL: test_a_reservation_with_an_invalid_launch_is_refused (__main__.LaunchTest.test_a_reservation_with_an_invalid_launch_is_refused) (spoil='no_kind')
```

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_mutant_red.log
FAIL: test_a_rejoin_never_drops_a_launch (__main__.LaunchTest.test_a_rejoin_never_drops_a_launch) (kind='launch')
```

a cwd that is no string, an env that is no object and sources that are
a string crash instead of being refused, and null sources crash too;
an env name outside the five, a relative or empty state path and work
claims that are not JSON are kept;

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_mutant_red.log
ERROR: test_an_invalid_launch_is_refused (__main__.LaunchTest.test_an_invalid_launch_is_refused) (case='a cwd of a number')
```

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_mutant_red.log
ERROR: test_a_joined_launch_is_kept_on_its_entry_and_its_reservation (__main__.LaunchTest.test_a_joined_launch_is_kept_on_its_entry_and_its_reservation) (sources=None)
```

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_mutant_red.log
FAIL: test_an_invalid_launch_is_refused (__main__.LaunchTest.test_an_invalid_launch_is_refused) (case='an env name outside the five')
```

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_mutant_red.log
FAIL: test_an_invalid_launch_is_refused (__main__.LaunchTest.test_an_invalid_launch_is_refused) (case='work claims that are not JSON')
```

and a `--launch` without `--join-set` joins, and `--launch null` joins
with no launch:

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_mutant_red.log
FAIL: test_a_launch_needs_a_join (__main__.LaunchTest.test_a_launch_needs_a_join)
```

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_mutant_red.log
FAIL: test_a_launch_that_is_not_a_launch_object_is_no_answer (__main__.LaunchTest.test_a_launch_that_is_not_a_launch_object_is_no_answer) (join=('--join-set',), case='null')
```

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_mutant_red.log
FAILED (failures=15, errors=6)
```

Its green is at 979051182 (kept as `refs/keep/f1100-a2-fix-979051182`),
with `admission_test`, `deferred_launch_test` and `foreman_test`:

```capture=docs/plan/notes/f1100-waiting-set/captures/a2_green.log
Executed 4 out of 4 tests: 4 tests pass.
```

| Property | Says |
|---|---|
| `NoOverAdmission` | on every pool, what admission has let in (decided, reserved or running) never passes the slots, the screen rule or the pool's own limit, never below its target (`formal/admission_combined.tla:ExemptCeiling`), counting the reading and the held charges; also between a decision and its start; a free pool's slots only |
| `RankFromWork` | F948: an entry that has asked ranks no worse than any item it serves (its own and every item whose message joined it), nor than any item it unblocks (for quota-control work, every item waiting), whoever launched it |
| `ArrivalsDistinct` | no two waiting entries share an arrival, so the walk's order is total however often recurring work asks again |
| `PriorityOrder` | no step admits an entry while an entry before it in the order russ and Main set (rank, then arrival) that shares a pool with it, and that is not hopeless, still waits, unless the admitted entry is exempt and the pace line alone holds the other (`Passes`) |
| `OwnTurnFirst` | F1083, per item: no step admits a launch for an item while a turn for it, of no worse rank, asked before it and sharing a pool, still waits; no exception, since the exemption is the item's and a turn and a launch of one item are exempt alike |
| `ServedWhenFits` | Decide is maximal: the walk leaves an entry waiting only when the predicate refuses it, or an entry before it on a pool it shares, and that a release could serve (not hopeless), still waits and is one it may not pass; judged at its own turn in the walk |
| `ExemptAdmitted` | F888's guarantee over the set, for the stopgap exemption (an open outage covers the item, or it is on a change's path to landing): an exempt entry the predicate with pacing off admits waits only behind an earlier entry held hard, never behind the pace line or an entry it alone holds; judged at its own turn in the walk |
| `EventuallyServed` | every waiting entry is admitted, cancelled, or hopeless; under weak fairness of the decision and the walk (`Decide`, `WalkStep`), readings, time, the reset, starts and the emergency bypass and strong fairness of ends and of the start of the order's own job, with no fairness for requests, messages, failed starts, cancels, changes of the order, repeats or reviews |
| `PassedServedAtReset` | a hopeless entry waiting before the model's last window is admitted or cancelled, unless it is hopeless again in the last window; it is never refused for good |
| `PacedNeverHopeless` | an entry the pace line alone refuses (admitted with pacing off) is never hopeless to the walk |
| `PacedBlocks` | such an entry, reached unblocked by the walk, blocks its pools (for the ordinary entries at least) for the rest of the walk |
| `HopelessUntilReset` | an entry hopeless in a window stays hopeless until a reset, the window's (`Reset`) or a recorded token's (`TokenReset`), or a change of its claim (`WorkClaimFor`) |
| `WaitingHopelessUntilReset` | the same for an entry that waits in both states, the only one the walk and the properties judge `Hopeless` of; `HopelessUntilReset` implies it, and `hopelessHeld` breaks it |
| `InheritsBetterClass` | a waiting turn's entry never ranks worse than an item whose message joined it |
| `FreePoolNotIdle` | with no event pending, while a coordinator's turn waits, the work it queued for a free pool with a free slot is not left unasked or waiting |
| `TopServed` | no deadlock on the order (russ, 2026-11-20, Main message 872): an entry whose item russ or Main puts first is served, unless it cannot fit before its pool's reset or is taken out of first place again |
| `EmergencyServed` | the break-glass path (russ, 2026-11-20, Main message 875): work an open emergency row covers runs once the physical limits let it, even when admission never decides again |

**Fairness.** The walk, readings, time, the reset, starts and the
emergency bypass are weakly fair
(`formal/admission_waiting_set.tla:Spec`): each, once enabled for good,
is taken. Ends, and the start of the order's own job, are strongly fair.
`Start` and `End` need no walk under way (`~Walking`), and requests, cancels
and repeats, which have no fairness, start walks without end in a run
that is not otherwise stuck; under weak fairness a start or an end that
such walks keep disabling never comes. That is a gap of the model, not a
mistake of the design. With every start and end weakly fair (5f9728401,
kept as `keep/f948-971-known-bugs-run`), `queuedReRank` failed with rr
running, the change of the order applied, and y waiting only because rr
never ended. Main's ruling (Main 973): that is not the bug
`queuedReRank` names; close the gap with the minimum, strong fairness on
`End`, and widen it only on a trace that shows starvation. With ends
alone strongly fair (c1f7e442a, kept as `keep/f948-973-sf-end-run`), the
run showed one: rr is reserved and never starts (State 5), while x asks
(State 8), goes from waiting to done (State 11) and to absent (State
12), and asks again (back to State 8):

```capture=docs/plan/notes/f1100-waiting-set/captures/sf_end_only_known_bug_admission_waiting_set_queued_re_rank_test.log
State 5: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {}
/\ tick = 1
/\ arr = [x |-> 0, y |-> 0, rr |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [x |-> "absent", y |-> "absent", rr |-> "reserved"]
/\ sent = [x |-> {}, y |-> {}, rr |-> {}]
/\ ws = {}
/\ top = {"iB"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/sf_end_only_known_bug_admission_waiting_set_queued_re_rank_test.log
State 8: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {}
/\ tick = 1
/\ arr = [x |-> 2, y |-> 1, rr |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<"x", "y">>
/\ status = [x |-> "waiting", y |-> "waiting", rr |-> "reserved"]
/\ sent = [x |-> {}, y |-> {}, rr |-> {}]
/\ ws = {"x", "y"}
/\ top = {"iB"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/sf_end_only_known_bug_admission_waiting_set_queued_re_rank_test.log
State 11: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {}
/\ tick = 1
/\ arr = [x |-> 2, y |-> 1, rr |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = TRUE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [x |-> "done", y |-> "waiting", rr |-> "reserved"]
/\ sent = [x |-> {}, y |-> {}, rr |-> {}]
/\ ws = {}
/\ top = {"iB"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/sf_end_only_known_bug_admission_waiting_set_queued_re_rank_test.log
State 12: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {}
/\ tick = 1
/\ arr = [x |-> 2, y |-> 1, rr |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = TRUE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [x |-> "absent", y |-> "waiting", rr |-> "reserved"]
/\ sent = [x |-> {}, y |-> {}, rr |-> {}]
/\ ws = {}
/\ top = {"iB"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/sf_end_only_known_bug_admission_waiting_set_queued_re_rank_test.log
Back to state 8: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
```

So the start of the order's own job is strongly fair too, and
`queuedReRank` fails as it names, the change waiting behind the work it
would re-rank (below). Strong fairness goes no further: no trace has
shown another start starve, and with every start strongly fair
(564d6c85e, kept as `keep/f948-974-sf-all-starts`) `hopelessBlocks` and
`dropHopeless` ran past their timeouts, 900 and 300 seconds
(`captures/sf_all_starts_known_bug_*.log`). Time stalls during endless
walks too, but the cells where that can happen say so and are built so
that the properties they check do not need it (the re-rank and repeat
cells, above).

`OwnTurnNeverPassed` and its witness are gone with `OwnTurnFirst`'s
exception: under classes a launch could be exempt by its own claim
while the turn of its name was not, so the exception was needed and the
witness showed it reached; with the exemption a property of the item,
the exception has nothing left to admit. `OneClassPerOwner` is gone
with the names it judged: a name no longer carries a rank, and
`RankFromWork` says what an entry's rank is. `DutyAdmitted` is
`ExemptAdmitted`, for the stopgap exemption, and it and
`ServedWhenFits` are now action properties judged at the entry's own
turn in the walk, on the reservations made before it, so that any
number of exempt entries may share a pool (below). `Emergency` is a
subset of `Covers` by assumption: an emergency row is an outage row
(russ, "Standing, reviewed after", relayed in Main message 877).

**More than one exempt entry.** One outage's claim exempts every job
whose work its row covers (`tools/agents/admission.py:outage_row`): F1156
covers a foreman's turns and every worker launched for its rows, and the
path to landing exempts every review and fix round of a change, so
several exempt entries share a pool. The model no longer assumes one
(the cells' `OneExemptEntry` is gone). `ServedWhenFits` and
`ExemptAdmitted` judge each entry at its own turn in the walk, on the
state before the step that reserves or leaves it, so a reservation a
later exempt entry makes cannot excuse an earlier one. `Passes` lets an
exempt entry pass only an entry that is not exempt itself and that the
pace line alone holds (refused at first hand, or behind an earlier
entry), so `PriorityOrder` also judges the order among exempt entries.
The base cell has two exempt entries on pA (t1, an outage's, and l1, on
its path to landing); the two-exempt cell
(`formal/MC_admission_waiting_set_exempt2.tla`) has an outage's x1
(rank 0) and x2 on its change's path (rank 2) beside p1 (rank 1),
which the pace line holds at tick 0: with every cost 1 both fit beside
each other (`admission_waiting_set_exempt2_test`), with every cost 2
only one does (`admission_waiting_set_exempt2_cost_two_test`). Two
controls: `exemptByArrival` ranks every exempt entry first, and x2
(rank 2) is reserved ahead of p1 (rank 1) in room only one of them
fits, which `PriorityOrder` catches;
`oneExemptPerPool` lets an exempt entry pass the pace line only while no
other exempt entry holds its pool, and x2 waits behind the paced p1
beside a reserved x1, which `ExemptAdmitted` catches.

Why `PacedNeverHopeless` holds: an entry admitted with pacing off in
the present state is admitted with pacing off with nothing reserved or
running (fewer charges and slots), and at the reset's tick the pace term
is the target term; so it is admitted on the reset's line, and is not
hopeless.

The design's runs. The first cell checks every property but
`WaitingHopelessUntilReset` (which `HopelessUntilReset` implies),
`InheritsBetterClass` and `FreePoolNotIdle` (it has no message and no
free pool), `TopServed` and `EmergencyServed` (no change of the order
and no emergency) and `ArrivalsDistinct` (no recurring work); the held
turn's cell, run with iR reaching review and with it reviewed from the
start (`admission_waiting_set_turns_exempt_test`), checks
`InheritsBetterClass` and `FreePoolNotIdle` too and omits the other
four; the order's cell checks `PriorityOrder` and `TopServed`, and the
emergency's cell `EmergencyServed`, each with `NoOverAdmission`;
`ArrivalsDistinct` is checked in every cell where work recurs, the
repeat cell and the order's (x recurs, `CellRecurring`); the held
turn's re-rank cell checks it too, as a regression check only: no entry
there recurs, and none is the order's own job (`CellKind` has no
"control" entry there; only `queuedReRank` sends one through the set):

```capture=docs/plan/notes/f1100-waiting-set/captures/work_admission_waiting_set_test.log
260987 states generated, 78723 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 31.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 7 and the 95th percentile is 3).
Finished in 11min 53s at (2026-11-22 04:52:35)
tlc_test: TLC exited with status 0
tlc_test: PASS: no error found
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_admission_waiting_set_turns_test.log
117059 states generated, 28032 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 25.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 8 and the 95th percentile is 3).
Finished in 01min 30s at (2026-11-22 04:54:07)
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

### A dead holder's release reads the holders first

`Fail` releases reserved work, never running work (F1202): a reservation
whose holder, the starter, has exited is kept while a foreman carrying its
key runs. The code reads two things outside the ledger's lock, the holder's
`/proc` stat and the running foremen's command lines, and the starter may
launch its job and exit between the two reads. The waiting-set model has no
processes, so `formal/admission_holder_release.tla` models one reservation,
its starter, its job and one releaser, with the two reads as separate steps
and the launch as two, a fork and the child's exec: the scan sees the job
only after its exec, once it is a `foreman.py` process whose argv carries
`--reservation-id K`, as `tools/agents/admission.py:running_models` reads
it.

Variant `holdersFirst`, the design, reads the holders, then the running
jobs, and relies on one obligation of the starter: it does not exit between
its job's fork and exec. No launcher starts a job with `--reservation-id`
yet; the one that will, the starter of plan item 3, must start the job
through `subprocess.Popen` or anything else that waits for the exec. `Popen`
returns only once the child has exec'd or failed to (CPython v3.12.3,
`Lib/subprocess.py`, `Popen._execute_child` for POSIX: "Wait for exec to
fail or succeed"). With it, a holder seen dead launches nothing after, so a
job it launched is running at the scan or has ended. The design keeps a
running job's reservation (`RunningKept`) and still releases one whose
starter died with no job launched (`DeadReleased`).

The runs below are at dacd4220d (kept as
`refs/keep/f1100-slice3-dacd4220d`); the `exitBeforeExec` red is at
b5e517c7a (kept as `refs/keep/f1100-slice3-b5e517c7a`); each capture's
`code:` line says so. The design cell's final count:

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_fork_exec_model.log
86 states generated, 48 distinct states found, 0 states left on queue.
```

Two known bugs each break one half of that. `scanFirst`
(`formal/known_bugs/admission_holder_release_scan_first.cfg`) reads the
running jobs first, then the holders: a launch and the starter's exit
between the reads fail the reservation of a running job, whose charge is
then lost.

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_fork_exec_scan_first_known_bug.log
Error: Invariant RunningKept is violated.
```

`exitBeforeExec`
(`formal/known_bugs/admission_holder_release_exit_before_exec.cfg`) reads
the holders first but lets the starter exit between fork and exec, as a
shell's `&` followed by the shell's exit would: the holder is read dead,
the scan misses the job that has not exec'd yet, and the job then runs
with its reservation failed. Before the model had the fork, the cell could
not be stated: TLC refused the unknown variant, an assumption it found
false, so this red is the configuration's and not a result of the model:

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_exit_before_exec_red.log
tlc_test: FAIL: expected TLC to report a violation (exit status 12 or 13), got 10
```

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_exit_before_exec_known_bug.log
Error: Invariant RunningKept is violated.
```

**The starter's relay (plan item 3, slice B).** The starter starts an
admitted launch as `tools/agents/deferred_launch.py:start_again` starts
a record, with `--detach`, so that the run has its `run.log` and
`run.pid`. The job is then a relay of two processes, both carrying
`--reservation-id K`: the foreman the starter starts launches the
detached run (`tools/agents/foreman.py:launch_detached`, a `Popen`) and
exits. The model above has a job of one process and a scan that reads
every process at once, so it did not cover the relay. The scan is not
one read: `tools/agents/admission.py:started_keys` lists `/proc` and
then reads each pid's command line, and a process that exits in between
is not seen. The model now has both: the scan lists the pids, then
reads each, and a job may be the relay (`Hand`, the detached run's fork,
then its `Exec`, then `HandEnd`, the first foreman's exit).

The design adds one obligation of the starter, of the same kind as the
first: it waits for the foreman it started to exit, which also gives it
that foreman's exit for a failed start. A holder seen dead then has no
relay in flight, unless the starter was interrupted (below), so the job
is the detached run, which the scan lists or which has ended. Variant
`relay` is that design
(`formal/MC_admission_holder_release_relay.cfg`), and `relayNoWait`
(`formal/known_bugs/admission_holder_release_relay_no_wait.cfg`) the
starter that does not wait: the holder is read dead, the scan lists the
first foreman alone, which hands over and exits before its command line
is read, and the detached run runs with its reservation failed. Main
ruled the wait the design and `relayNoWait` its known bug (Main's,
2026-11-23, row F1100, not russ's words). The variants of one process
keep their verdicts under the scan of pids.

The cells fail first, at c722a04e0, in
`captures/holder_release_relay_red.log`, where the old model refuses
the new variants:

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_relay_red.log
tlc_test: FAIL: expected TLC to report a violation (exit status 12 or 13), got 10
```

With the model (d6f5390aa), in `captures/holder_release_relay_green.log`,
the relay's design cell:

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_relay_green.log
445 states generated, 238 distinct states found, 0 states left on queue.
```

and the first five variables of the last state of `relayNoWait`'s
counterexample, the first foreman gone and the detached run running with
its reservation failed:

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_relay_green.log
/\ seenStarted = FALSE
/\ proc = <<"gone", "running">>
/\ alive = FALSE
/\ listed = {1}
/\ res = "failed"
```

The five targets of the model pass there:

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_relay_green.log
Executed 5 out of 5 tests: 5 tests pass.
```

**The starter.** `tools/agents/deferred_launch.py:start_admitted` is the
starter of the set, run by the sweep before its records: it runs
`admission.py decide`, whose holder is the sweep, and starts each launch
the decision reserved from the launch object its reservation keeps, as
`ARGV --detach --reservation-id KEY` in the launch's `cwd`, its `env`
over the sweep's own (less `LAUNCHER_ENV`). It waits for that foreman to
exit (`subprocess.run`), the relay's obligation above. A start that exits
nonzero, or cannot run, and a launch's reservation that keeps no launch,
is the start-failed event
(`decide --event start-failed --reservation-id KEY`): the reservation is
released, and what that decision reserves is started in turn. A key
whose entry the starter could not read is a failed start too, and that
key may be a turn's, whose reservation is its drainer's. Of the two
cuts, a starter that sends no start-failed when its read failed and an
event that leaves a turn's reservation, the second is the one built:
`admission.py decide` reads the key's kind in the event's own
transaction, which the starter could not, and leaves a turn's
reservation, saying so on stderr. Only after the event is the launcher
told, through the launch's notify command, whether the
reservation was released or decide gave no answer, since a message sent
first would say what had not happened yet; a notify command that cannot
run is said on stderr and the queue goes on. If the starter unwinds,
the launches' reservations not yet started, or whose start failed, are
released (`reservation-failed`, as `foreman.py:Unstarted` does), and the
exception it unwinds is kept. A turn's reservation is left: decide
leaves it with no holder for its drainer, which may already be running
on it, and `reservation-failed` would delete it whoever holds it. The
starter reads the ledger for which keys are turns', and with the ledger
unreadable it releases none; the launches' reservations, which it
holds, go to the holder release once it has exited. `start_admitted`
keeps each key's state, queued, in flight, started or failed, and one
store changes it, so an interrupt at any line finds the key in the
state before the store or after it: an unwind in the start-failed
decide releases the failed key with the rest, and one just after a
start succeeded keeps the started key. A decide with no answer starts
nothing and is said on stderr.

The start in flight, and a start that succeeded, are not released on
the unwind: the foreman may have started the detached run, which holds
the reservation from then on, and `reservation-failed` fails a
reservation whoever holds it, so it would drop the slot and charge of a
running job, against `RunningKept`. The key is left to the holder
release (`Ledger.release_dead`), which keeps it while a foreman.py
process carrying it runs and fails it once none does and its holder has
gone. The model's starter never fails its own key in the design
(`unwindRelease` is the known bug that does); a test interrupts
`start_admitted` at every line after a start succeeds and checks that
the code does not either (`deferred_launch_test.py`,
`test_a_started_key_is_released_by_no_unwind`).

The test fails first, at eb10f4999, in `captures/f1100_b_started_red.log`,
where a started key left the flight list one line before the queue:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_started_red.log
FAIL: test_a_started_key_is_released_by_no_unwind (__main__.StarterTest.test_a_started_key_is_released_by_no_unwind) (line=576)
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_started_red.log
AssertionError: Lists differ: [['admission', 'reservation-failed', '--re[42 chars]k2']] != []
```

With the code, at aed1c74fe, it passes with the 21 targets of the
stamp's green run below, in `captures/f1100_b_started_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_started_green.log
Executed 21 out of 21 tests: 21 tests pass.
```

They are kept as `refs/keep/f1100-b-cap-eb10f4999` and
`refs/keep/f1100-b-cap-aed1c74fe`.

A turn's key left on the unwind has three tests
(`test_a_starter_that_unwinds_leaves_a_queued_turn_to_its_drainer`,
`test_a_turn_the_start_failed_decide_reserved_is_left_on_unwind` and
`test_an_unwind_that_cannot_read_the_ledger_releases_nothing`). They fail
first, at 7f5b307f6, in `captures/f1100_b_turn_red.log`, where the unwind
released the turn's k2 with the launches' keys:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_turn_red.log
AssertionError: Lists differ: [['ad[21 chars]n-failed', '--reservation-id', 'k2', '--reservation-id', 'k3']] != [['ad[21 chars]n-failed', '--reservation-id', 'k3']]
```

With the code, at 97a6c9e9d, they pass with the same 21 targets, in
`captures/f1100_b_turn_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_turn_green.log
Executed 21 out of 21 tests: 21 tests pass.
```

They are kept as `refs/keep/f1100-b-cap-7f5b307f6` and
`refs/keep/f1100-b-cap-97a6c9e9d`.

The start-failed event that leaves a turn's reservation, the cut chosen
above, has its test in `admission_test.py`
(`test_start_failed_leaves_a_turns_reservation_to_its_drainer`). It
fails first, at a9d47cbb5, in `captures/f1100_b_turn_failed_red.log`,
where the event deleted the turn's reservation and the next entry took
its slot:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_turn_failed_red.log
AssertionError: Tuples differ: (0, 'reserved: next\n', 'admission: decide eve[14 chars]d\n') != (0, '', "admission: entry head is a turn's, le[54 chars]d\n")
```

With the code, at cb78288d9, it passes with the same 21 targets, in
`captures/f1100_b_turn_failed_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_turn_failed_green.log
Executed 21 out of 21 tests: 21 tests pass.
```

They are kept as `refs/keep/f1100-b-cap-a9d47cbb5` and
`refs/keep/f1100-b-cap-cb78288d9`.

The unwind is not the relay's `Exit` after a wait: `subprocess.run`
sends its child SIGKILL before it re-raises ("except:  # Including
KeyboardInterrupt, communicate handled that." then `process.kill()`;
CPython v3.12.3, `Lib/subprocess.py`, `run`), and on a
KeyboardInterrupt `Popen.__exit__` waits for it at most
`_sigint_wait_secs`, so the starter may leave before its foreman is
reaped, and that foreman may die inside `Popen` with the detached run
forked and not yet exec'd. `formal/admission_holder_release.tla:Kill`
is that step, in Variant `relay` (Main's, 2026-11-28, row F1100, not
russ's words). A killed foreman forks nothing after the kill: the
kernel refuses a fork while a signal is pending, and a fatal one ends
a fork in the middle ("Let kill terminate clone/fork in the middle",
`-ERESTARTNOINTR` and `-EINTR` in Linux v6.8,
`kernel/fork.c:copy_process`), so the detached run is forked before
the kill or never. The relay's design then rests on what the scan
reads: a fork(2) child is a duplicate of its parent's memory, argv
included, and a vfork(2) child runs in its parent's memory, until each
execs, and CPython uses vfork when it can (v3.12.3,
`Modules/_posixsubprocess.c:do_fork_exec`). The detached run's parent
is the foreman the starter started, whose argv carries
`--reservation-id K`, so the scan
(`tools/agents/admission.py:started_keys`) sees K in that child from
its fork on (`formal/admission_holder_release.tla:CarriesK`); the
foreman's own fork, a copy of the starter, carries none. The stamp
below does not make the argument moot: once the foreman holds K, a
kill after its fork leaves the holder dead, and the run is kept only
because it carries K from its fork; a kill before the fork leaves no
run, and the release frees K. With `Kill` and `CarriesK`, the design
keeps `RunningKept`, and two known bugs break it:
`unwindRelease`
(`formal/known_bugs/admission_holder_release_unwind_release.cfg`), the
unwind that fails the key in flight itself, as the code did, and
`forkUnseen`
(`formal/known_bugs/admission_holder_release_fork_unseen.cfg`), a scan
that sees only exec'd processes. The other queued launches' keys were
never started, or their start failed, so no process but the starter
holds them, and the unwind releases them as the model's `Release` would
once the starter had gone. A turn's key is not the starter's: its
reservation has no holder (`admission.py:decide` unclaims it) and is
its drainer's, so the unwind leaves it, as the holder release does
(`Ledger.release_dead` keeps a reservation with no holder). The model
has one key, the starter's, and no turn, so this is the code's and its
tests', not a step of the model.

The two cells fail first, at 3f8b675f2, in
`captures/holder_release_unwind_red.log`, where the old model refuses
the new variants:

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_unwind_red.log
tlc_test: FAIL: expected TLC to report a violation (exit status 12 or 13), got 10
```

With the model (368944acc), in
`captures/holder_release_unwind_green.log`, the relay's design cell,
with `Kill`:

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_unwind_green.log
712 states generated, 336 distinct states found, 0 states left on queue.
```

the last state of `unwindRelease`'s counterexample, the detached run
exec'd and running when the unwind kills the first foreman and fails
the key:

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_unwind_green.log
/\ seenStarted = FALSE
/\ proc = <<"gone", "running">>
/\ alive = TRUE
/\ listed = {}
/\ res = "failed"
```

and of `forkUnseen`'s, the scan having listed the detached run while it
was forked and read it as carrying no key, which then execs and runs on
the failed reservation:

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_unwind_green.log
/\ seenStarted = FALSE
/\ proc = <<"gone", "running">>
/\ alive = FALSE
/\ listed = {2}
/\ res = "failed"
```

The seven targets of the model pass there:

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_unwind_green.log
Executed 7 out of 7 tests: 7 tests pass.
```

**The foreman's stamp.** The relay above rested on the starter staying
alive until its foreman exits, and nothing holds it to that: the sweep
may die at any step without killing that foreman, by a SIGTERM, a
SIGKILL, or a KeyboardInterrupt inside `Popen.__init__` after the fork
(`formal/admission_holder_release.tla:Die`). `deferred_launch.py`
installs no SIGTERM handler, so a SIGTERM ends the sweep with no unwind,
and under the refresh unit the sweep runs in a transient unit of its own
with `KillMode=process` (`dashboard_lanes.py:outliving_command`), whose
stop signals the unit's main process alone (systemd.kill(5)): a stop
kills the sweep and leaves the foreman it started running. That is why
the stamp is there, for whoever next changes the sweep's unit.
The foreman the starter started therefore stamps itself as the key's
holder (`admission.py reservation-hold`, `Ledger.hold`) before it starts
its detached run, in the ledger's lock, and a refused stamp, the key
released or completed since, starts nothing and exits 2, the starter's
failed start (`formal/admission_holder_release.tla:Stamp`; Main's,
2026-11-28, row F1100, not russ's words). A holder that is the foreman
is alive while it runs (`HolderAlive`), so the starter's death no longer
lets the releaser read the key's holder as dead while the foreman
hands the key on. The known bug `noStamp`
(`formal/known_bugs/admission_holder_release_no_stamp.cfg`) is the relay
without the stamp.

The cell fails first, at 9cff544e5, in
`captures/holder_release_stamp_red.log`, where the old model refuses
the new variant:

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_stamp_red.log
tlc_test: FAIL: expected TLC to report a violation (exit status 12 or 13), got 10
```

With the model (a38c7204f), in `captures/holder_release_stamp_green.log`,
the relay's design cell, with `Stamp` and `Die`:

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_stamp_green.log
1216 states generated, 506 distinct states found, 0 states left on queue.
```

and `noStamp`'s counterexample: the starter dies with its foreman
forked (`Die`), the releaser reads the holder dead and lists that
foreman, which carries no key yet; it execs, hands on and the detached
run execs before the scan's second read, and the release fails the key
of a running job:

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_stamp_green.log
State 3: <Die line 104, col 8 to line 105, col 76 of module admission_holder_release>
```

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_stamp_green.log
/\ proc = <<"running", "running">>
/\ alive = FALSE
/\ listed = {1}
/\ res = "failed"
```

The eight targets of the model pass there:

```capture=docs/plan/notes/f1100-waiting-set/captures/holder_release_stamp_green.log
Executed 8 out of 8 tests: 8 tests pass.
```

The tests of the stamp, of foreman's call before its detached run and
of an unwind in the start-failed decide fail first, at a9c9b8b68, in
`captures/f1100_b_hold_red.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_hold_red.log
AttributeError: 'Ledger' object has no attribute 'hold'
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_hold_red.log
AssertionError: Lists differ: [] != [['reservation-hold', '--reservation-id', 'K']]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_hold_red.log
AssertionError: Lists differ: [['ad[21 chars]n-failed', '--reservation-id', 'k2']] != [['ad[21 chars]n-failed', '--reservation-id', 'k1', '--reservation-id', 'k2']]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_hold_red.log
Executed 4 out of 4 tests: 4 fail locally.
```

With the code, at 3cbcc61e7, they pass with the other starter, dashboard
and foreman targets, the join's and the holder release's model cells and
the repository's checks, in `captures/f1100_b_hold_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_hold_green.log
Executed 21 out of 21 tests: 21 tests pass.
```

The captures name 9cff544e5, a38c7204f, a9c9b8b68 and 3cbcc61e7, kept as
`refs/keep/f1100-b-cap-9cff544e5`, `refs/keep/f1100-b-cap-a38c7204f`,
`refs/keep/f1100-b-cap-a9c9b8b68` and `refs/keep/f1100-b-cap-3cbcc61e7`.

A turn's reservation is its drainer's to start. Stamped with the sweep as
holder, it would be failed by the next decide's `release_dead` once the
sweep exited, so `Ledger.claim` leaves a turn's reservation unclaimed and
`decide` unclaims the turns it reserves, but for a join of the turn
itself, whose joiner holds it. The sweep reads admission's ledger for its
records after the starter's decision, which writes it: read before, a
pool that decision reserved was told idle.
`tools/agents/dashboard_lanes.py:admission_waits` runs the sweep when the
ledger holds a waiting entry or a launch's open reservation with a null
holder (`Ledger.unclaimed_launches`, what `Ledger.claim` stamps), not
only when a record is left. It reads the ledger through admission's own
reader, `admission_reservations.read`, so a ledger that cannot be read,
or that the reader's checks refuse, is said on stderr and starts nothing,
rather than reading as no work. `admission_reservations.is_turn` is the
one test of a turn's entry, for the claim, the decision, the starter and
the dashboard alike.

The tests fail first, at ede410fd7, in `captures/f1100_b_starter_red.log`:
the starter does not exist, and the dashboard does not start the sweep
for an unclaimed reservation:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_starter_red.log
AttributeError: module 'deferred_launch' has no attribute 'start_admitted'
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_starter_red.log
AssertionError: 0 != 1
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_starter_red.log
Executed 2 out of 2 tests: 2 fail locally.
```

With the code (24aecc880), in `captures/f1100_b_starter_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_starter_green.log
Executed 2 out of 2 tests: 2 tests pass.
```

The captures name c722a04e0, d6f5390aa, ede410fd7 and 24aecc880, kept
as `refs/keep/f1100-b-cap-c722a04e0`, `refs/keep/f1100-b-cap-d6f5390aa`,
`refs/keep/f1100-b-cap-ede410fd7` and `refs/keep/f1100-b-cap-24aecc880`:
the branch's model tests, model, tests and code commits have their
trees. They ran with `--test_summary=short`, so their bodies hold
Bazel's line for each target.

The tests of the release before the launcher is told, of a release on
unwind, of a launch reservation with no launch, of a turn left unclaimed,
of the ledger read after the decision and of an unreadable ledger fail
first, at 960191031, in `captures/f1100_b_release_red.log`. Among them:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_release_red.log
AssertionError: Lists differ: [('k1', 'no launch')] != [('k1', 'start failed: no launch kept')]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_release_red.log
AssertionError: {'pid': 2, 'start_time': '100'} is not None
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_release_red.log
AssertionError: Lists differ: ['launch', 'turn'] != ['launch']
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_release_red.log
Executed 4 out of 4 tests: 4 fail locally.
```

With the code, at 34116ee84, they pass with foreman's tests and the
holder release's five cells, in
`captures/f1100_b_release_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_release_green.log
Executed 10 out of 10 tests: 10 tests pass.
```

They are kept as `refs/keep/f1100-b-cap-960191031` and
`refs/keep/f1100-b-cap-34116ee84`, the trees of the branch's tests and
code commits but for the note and its captures, which are no input of
the runs.

The tests of the dashboard's read through admission's reader, of
`Ledger.unclaimed_launches` and of `is_turn` fail first, at b95839df3, in
`captures/f1100_b_reader_red.log`. The dashboard started the sweep for a
ledger whose unclaimed reservation or waiting entry is not whole:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_reader_red.log
AttributeError: 'Ledger' object has no attribute 'unclaimed_launches'
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_reader_red.log
Executed 3 out of 3 tests: 1 test passes and 2 fail locally.
```

With the code, at 5d6b64439, they pass with admission's and foreman's
tests, in `captures/f1100_b_reader_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_reader_green.log
Executed 5 out of 5 tests: 5 tests pass.
```

They are kept as `refs/keep/f1100-b-cap-b95839df3` and
`refs/keep/f1100-b-cap-5d6b64439`, the trees of the branch's tests and
code commits for the reader but for the note and its captures, which
are no input of the runs.

Every capture of the starter above was taken before the branch was
rebased onto slice A3's landed form (f659d28c2); the commits and trees
it names are those of the branch before that rebase. At 57710d093,
tree 76d42cfc139e, the rebased branch with the README naming
`start_admitted` as the starter, A3's tests, the starter's and both
models' cells pass with the repository's shape and style checks, in
`captures/f1100_b_rebased_green.log`, kept as
`refs/keep/f1100-b-cap-57710d093`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_rebased_green.log
Executed 18 out of 18 tests: 18 tests pass.
```

The tests of the unwind that leaves the start in flight and of a
turn's "left to its drainer" fail first, at a12e7f73e, in
`captures/f1100_b_unwind_red.log`: the unwind released the interrupted
key with those after it, and a turn was "no launch":

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_unwind_red.log
AssertionError: Lists differ: [['ad[21 chars]n-failed', '--reservation-id', 'k2', '--reservation-id', 'k3']] != [['ad[21 chars]n-failed', '--reservation-id', 'k3']]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_unwind_red.log
AssertionError: Lists differ: [('k1', 'no launch')] != [('k1', 'left to its drainer')]
```

With the code and the one-line docstring summaries, at bd03e5b4e, tree
31dbb13fa075, the same 18 targets pass, in
`captures/f1100_b_unwind_green.log`, kept as
`refs/keep/f1100-b-cap-a12e7f73e` and
`refs/keep/f1100-b-cap-bd03e5b4e`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_b_unwind_green.log
Executed 18 out of 18 tests: 18 tests pass.
```

## The known bugs

Each puts one mistake back (`formal/known_bugs/admission_waiting_set_*.cfg`)
and finds its counterexample, quoted below the table:

| Variant | The mistake | Breaks |
|---|---|---|
| `skip` | a refused entry blocks nothing: any fitting entry passes; run with nothing exempt (`CellCoversNone`, `CellReviewedNone`) | `PriorityOrder` |
| `global` | a refused entry blocks every pool; l1 charges pA alone and s1 pB alone | `ServedWhenFits` |
| `startBeforeReserve` | a decision charges nothing until the job starts: the `CLAIM_SECONDS` world | `NoOverAdmission` |
| `ownLaunchFirst` | a launch ranks before a turn of its rank; run with nothing exempt and l1 serving t1's item (`CellItemOfShared`) | `OwnTurnFirst` |
| `hopelessBlocks` | strict head of line: a hopeless entry still blocks; l2 charges pA and pB, s1 pB alone, and pA's target is 2 | `EventuallyServed` |
| `dropHopeless` | a hopeless entry is refused for good, out of the set; l1 costs 2 on pA, whose target is 2 | `PassedServedAtReset` |
| `hopelessNow` | hopeless judged on this reading's pace line, not the reset's | `PacedNeverHopeless` |
| `hopelessNow` (`hopeless_now_blocks.cfg`) | the same, checked against the walk | `PacedBlocks` |
| `unclassed` | a name in no list has no class: each job ranks by its own priority (t1 3, l1 1); run as `ownLaunchFirst` is | `OwnTurnFirst` |
| `paceBlocksExempt` | an entry the pace line alone holds blocks exempt entries too; l1 is exempt, its item on its path to landing | `ExemptAdmitted` |
| `claimExempt` | today's: only a typed duty or outage claim on the launch passes the pace line; l1, on its change's path to landing, has none | `ExemptAdmitted` |
| `launcherClass` | today's: an entry ranks by its launcher's class in the class table; t1 serves iT, which an outage puts first, and its launcher c1 has no class | `RankFromWork` |
| `noInherit` | an entry takes its own item's rank; nothing passes back through prerequisites; turns cell, where t1 (iX, rank 5) unblocks f1 (iF, rank 2) | `RankFromWork` |
| `turnDispatches` | today's: work for a free pool asks only while its coordinator's turn runs | `FreePoolNotIdle` |
| `keepClass` | a message about a better-ranked item joins a waiting turn, which keeps its rank: iR (rank 1) joins t1, which keeps iF's rank 2 | `InheritsBetterClass` |
| `hopelessHeld` | hopeless judged with the held charges and slots counted, not as released; turns cell | `WaitingHopelessUntilReset` |
| `exemptByArrival` | every exempt entry ranks first, so exempt entries order by arrival, not by their items' ranks; cost-two cell, where p1 (rank 1) and x2 (exempt, rank 2) cost 2 and only one fits | `PriorityOrder` |
| `oneExemptPerPool` | an exempt entry passes the pace line's hold only while no other exempt entry holds its pool; x1 (an outage's) and x2 (on its path to landing) are exempt, and pA has room for both | `ExemptAdmitted` |
| `queuedReRank` | a change of the order is a job of the set, applied only when it starts; rr is the change that puts y's item iB first | `TopServed` |
| `deadlockedNoBypass` | admission is stuck, and the emergency work goes through it too | `EmergencyServed` |
| `tokenNoRejudge` | a recorded reset token frees the pools but wakes no walk; large costs 2 on pA and pB, whose targets are 2 | `EventuallyServed` |
| `meterDrop` | a pool's reading falls within its window, with no reset and no token; tokens cell, no tokens | `HopelessUntilReset` |
| `meterDrop` (`meter_drop_waiting.cfg`) | the same, for an entry that waits | `WaitingHopelessUntilReset` |
| `onePrice` | admission charges every pool the cost of the cheapest pool the entry draws; tokens cell with `CellCostByPool` (large costs 3 on pA, 1 on pB); its counterexample is quoted under "The model", in the paragraph "A job of two models" | `NoOverAdmission` |

These are the model's red: each failing run shows the property catching
the mistake it names. The runs quoted here are at 8e01b63a7 (tree
3ad32540bd4a, kept as `keep/f948-977-cells-run`), where the
properties judge rank, claim and the pace line by the work
(`WorkRank`, `WorkClaimFor`, `PaceOnly`) and ends and the order's own
start are strongly fair (Fairness, above), the captures named
`work_known_bug_*.log`; there the order's own job neither fails to
start nor is cancelled (`Fail`, `Cancel`), so `queuedReRank` fails only
by waiting. TLC's counterexample is one of many, and a run taken again
may find another, so each sentence below says only what its quoted
states show; what a cell is built with (its costs, ranks and claims) is
in its `.cfg`. The design's cells were run again there
(`work_admission_waiting_set_*`), and the run times further down are
that run's.

**`skip`** (`PriorityOrder`): l2 asks first and s1 after it, and both
wait (State 4); the walk reserves s1 and leaves l2 waiting (State 6).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_skip_test.log
State 4: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {}
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 0, l2 |-> 1, s1 |-> 2]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<"l2", "s1">>
/\ status = [t1 |-> "absent", l1 |-> "absent", l2 |-> "waiting", s1 |-> "waiting"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {"l2", "s1"}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_skip_test.log
State 6: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {}
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 0, l2 |-> 1, s1 |-> 2]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [t1 |-> "absent", l1 |-> "absent", l2 |-> "waiting", s1 |-> "reserved"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_skip_test.log
tlc_test: PASS: found the expected violation: Action property PriorityOrder is violated
```

**`global`** (`ServedWhenFits`): t1 is reserved and l1 waits; s1 asks
after l1 (State 6). The walk blocks pA and pB at l1 (State 7) and ends
with s1 still waiting (State 8).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_global_test.log
State 6: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 1, l2 |-> 0, s1 |-> 2]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<"l1", "s1">>
/\ status = [t1 |-> "reserved", l1 |-> "waiting", l2 |-> "absent", s1 |-> "waiting"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {"l1", "s1"}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_global_test.log
State 7: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 1, l2 |-> 0, s1 |-> 2]
/\ blk = {"pA", "pB"}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<"s1">>
/\ status = [t1 |-> "reserved", l1 |-> "waiting", l2 |-> "absent", s1 |-> "waiting"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {"l1", "s1"}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_global_test.log
State 8: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 1, l2 |-> 0, s1 |-> 2]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<>>
/\ status = [t1 |-> "reserved", l1 |-> "waiting", l2 |-> "absent", s1 |-> "waiting"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_global_test.log
tlc_test: PASS: found the expected violation: Action property ServedWhenFits is violated
```

**`startBeforeReserve`** (`NoOverAdmission`): t1 is admitted and has not
started (State 3); l1 asks and is admitted too, with t1 still not
started (State 5).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_start_before_reserve_test.log
State 3: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 0
/\ arr = [t1 |-> 1, l1 |-> 0, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<>>
/\ status = [t1 |-> "admitted", l1 |-> "absent", l2 |-> "absent", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_start_before_reserve_test.log
State 5: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 1, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<>>
/\ status = [t1 |-> "admitted", l1 |-> "admitted", l2 |-> "absent", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_start_before_reserve_test.log
tlc_test: PASS: found the expected violation: Invariant NoOverAdmission is violated
```

**`ownLaunchFirst`** (`OwnTurnFirst`): t1, which asked first, still
waits at tick 2 when l1 asks after it (State 6); the walk reserves l1
and leaves t1 waiting (State 7).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_own_launch_first_test.log
State 6: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {}
/\ tick = 2
/\ arr = [t1 |-> 1, l1 |-> 2, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<"l1", "t1">>
/\ status = [t1 |-> "waiting", l1 |-> "waiting", l2 |-> "absent", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {"t1", "l1"}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_own_launch_first_test.log
State 7: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {}
/\ tick = 2
/\ arr = [t1 |-> 1, l1 |-> 2, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<"t1">>
/\ status = [t1 |-> "waiting", l1 |-> "reserved", l2 |-> "absent", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {"t1", "l1"}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_own_launch_first_test.log
tlc_test: PASS: found the expected violation: Action property OwnTurnFirst is violated
```

**`hopelessBlocks`** (`EventuallyServed`): in window 2 l1 runs (State 7)
and then t1 (State 20); with both done, pA's reading is 2 and l2 and s1,
which asked after it, wait (State 22). The walk blocks pA and pB at l2
with s1 still to walk (State 24), and the run stutters there (State 26).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_hopeless_blocks_test.log
State 7: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 1, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 2
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<>>
/\ status = [t1 |-> "absent", l1 |-> "running", l2 |-> "absent", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_hopeless_blocks_test.log
State 20: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 2
/\ arr = [t1 |-> 1, l1 |-> 0, l2 |-> 2, s1 |-> 3]
/\ blk = {}
/\ window = 2
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<>>
/\ status = [t1 |-> "running", l1 |-> "ended", l2 |-> "waiting", s1 |-> "waiting"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_hopeless_blocks_test.log
State 22: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 2, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 2
/\ arr = [t1 |-> 1, l1 |-> 0, l2 |-> 2, s1 |-> 3]
/\ blk = {}
/\ window = 2
/\ pending = TRUE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<>>
/\ status = [t1 |-> "done", l1 |-> "done", l2 |-> "waiting", s1 |-> "waiting"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_hopeless_blocks_test.log
State 24: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 2, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 2
/\ arr = [t1 |-> 1, l1 |-> 0, l2 |-> 2, s1 |-> 3]
/\ blk = {"pA", "pB"}
/\ window = 2
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<"s1">>
/\ status = [t1 |-> "done", l1 |-> "done", l2 |-> "waiting", s1 |-> "waiting"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {"l2", "s1"}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_hopeless_blocks_test.log
State 26: Stuttering
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_hopeless_blocks_test.log
tlc_test: PASS: found the expected violation: Temporal properties were violated
```

**`dropHopeless`** (`PassedServedAtReset`): once l2 is done, pA and pB
read 1 (State 8); l1 asks and is refused (State 10); window 2's reset
puts both readings back to 0 with l1 still refused (State 11), and the
run stutters there (State 15).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_drop_hopeless_test.log
State 8: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 1, pB |-> 1]
/\ rev = {"iL"}
/\ tick = 2
/\ arr = [t1 |-> 0, l1 |-> 0, l2 |-> 1, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = TRUE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<>>
/\ status = [t1 |-> "absent", l1 |-> "absent", l2 |-> "done", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_drop_hopeless_test.log
State 10: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 1, pB |-> 1]
/\ rev = {"iL"}
/\ tick = 2
/\ arr = [t1 |-> 0, l1 |-> 1, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<>>
/\ status = [t1 |-> "absent", l1 |-> "refused", l2 |-> "done", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_drop_hopeless_test.log
State 11: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 1, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 2
/\ pending = TRUE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<>>
/\ status = [t1 |-> "absent", l1 |-> "refused", l2 |-> "done", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_drop_hopeless_test.log
State 15: Stuttering
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_drop_hopeless_test.log
tlc_test: PASS: found the expected violation: Temporal properties were violated
```

**`hopelessNow`** (`PacedNeverHopeless`): l2 asks at tick 0 and waits
(State 2), the state where `PacedNeverHopeless` fails (the PASS line).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_hopeless_now_test.log
State 2: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 0, l2 |-> 1, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<"l2">>
/\ status = [t1 |-> "absent", l1 |-> "absent", l2 |-> "waiting", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {"l2"}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_hopeless_now_test.log
tlc_test: PASS: found the expected violation: Invariant PacedNeverHopeless is violated
```

**`hopelessNow` (`hopeless_now_blocks.cfg`)** (`PacedBlocks`): l2 and l1
ask at tick 0, l2 first, and wait (State 4); the walk passes l2 blocking
no pool, with l1 still to walk (State 5).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_hopeless_now_blocks_test.log
State 4: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 2, l2 |-> 1, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<"l2", "l1">>
/\ status = [t1 |-> "absent", l1 |-> "waiting", l2 |-> "waiting", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {"l1", "l2"}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_hopeless_now_blocks_test.log
State 5: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 2, l2 |-> 1, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<"l1">>
/\ status = [t1 |-> "absent", l1 |-> "waiting", l2 |-> "waiting", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {"l1", "l2"}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_hopeless_now_blocks_test.log
tlc_test: PASS: found the expected violation: Action property PacedBlocks is violated
```

**`unclassed`** (`OwnTurnFirst`): t1, which asked first, still waits at
tick 2 when l1 asks after it (State 6); the walk reserves l1 and leaves
t1 waiting (State 7).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_unclassed_test.log
State 6: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {}
/\ tick = 2
/\ arr = [t1 |-> 1, l1 |-> 2, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<"l1", "t1">>
/\ status = [t1 |-> "waiting", l1 |-> "waiting", l2 |-> "absent", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {"t1", "l1"}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_unclassed_test.log
State 7: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {}
/\ tick = 2
/\ arr = [t1 |-> 1, l1 |-> 2, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<"t1">>
/\ status = [t1 |-> "waiting", l1 |-> "reserved", l2 |-> "absent", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {"t1", "l1"}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_unclassed_test.log
tlc_test: PASS: found the expected violation: Action property OwnTurnFirst is violated
```

**`paceBlocksExempt`** (`ExemptAdmitted`): l2 asks at tick 0 and l1
after it, and both wait (State 4); the walk blocks pA and pB at l2
(State 5) and ends with l1 waiting (State 6).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_pace_blocks_exempt_test.log
State 4: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 2, l2 |-> 1, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<"l2", "l1">>
/\ status = [t1 |-> "absent", l1 |-> "waiting", l2 |-> "waiting", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {"l1", "l2"}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_pace_blocks_exempt_test.log
State 5: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 2, l2 |-> 1, s1 |-> 0]
/\ blk = {"pA", "pB"}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<"l1">>
/\ status = [t1 |-> "absent", l1 |-> "waiting", l2 |-> "waiting", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {"l1", "l2"}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_pace_blocks_exempt_test.log
State 6: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 2, l2 |-> 1, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<>>
/\ status = [t1 |-> "absent", l1 |-> "waiting", l2 |-> "waiting", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_pace_blocks_exempt_test.log
tlc_test: PASS: found the expected violation: Action property ExemptAdmitted is violated
```

**`claimExempt`** (`ExemptAdmitted`): l1 asks at tick 0 (State 2), and
the walk ends with it waiting (State 3), the state where
`ExemptAdmitted` fails (the PASS line).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_claim_exempt_test.log
State 2: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 1, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<"l1">>
/\ status = [t1 |-> "absent", l1 |-> "waiting", l2 |-> "absent", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {"l1"}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_claim_exempt_test.log
State 3: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 0
/\ arr = [t1 |-> 0, l1 |-> 1, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<>>
/\ status = [t1 |-> "absent", l1 |-> "waiting", l2 |-> "absent", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_claim_exempt_test.log
tlc_test: PASS: found the expected violation: Action property ExemptAdmitted is violated
```

**`launcherClass`** (`RankFromWork`): t1 asks and waits with iT first in
the order (`top`) (State 2), the state where `RankFromWork` fails (the
PASS line).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_launcher_class_test.log
State 2: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {"iL"}
/\ tick = 0
/\ arr = [t1 |-> 1, l1 |-> 0, l2 |-> 0, s1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iT"}
/\ todo = <<"t1">>
/\ status = [t1 |-> "waiting", l1 |-> "absent", l2 |-> "absent", s1 |-> "absent"]
/\ sent = [t1 |-> {}, l1 |-> {}, l2 |-> {}, s1 |-> {}]
/\ ws = {"t1"}
/\ top = {"iT"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_launcher_class_test.log
tlc_test: PASS: found the expected violation: Invariant RankFromWork is violated
```

**`noInherit`** (`RankFromWork`): t1 asks after f1, and both wait (State
2), the state where `RankFromWork` fails (the PASS line).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_no_inherit_test.log
State 2: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pF |-> 0]
/\ rev = {}
/\ tick = 0
/\ arr = [t1 |-> 2, f1 |-> 1, l2 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<"f1", "t1">>
/\ status = [t1 |-> "waiting", f1 |-> "waiting", l2 |-> "absent"]
/\ sent = [t1 |-> {}, f1 |-> {}, l2 |-> {}]
/\ ws = {"t1", "f1"}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_no_inherit_test.log
tlc_test: PASS: found the expected violation: Invariant RankFromWork is violated
```

**`turnDispatches`** (`FreePoolNotIdle`): t1 asks and the walk leaves it
waiting; f1 has not asked, pF's reading is 0 and no event is pending
(State 3), the state where `FreePoolNotIdle` fails (the PASS line).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_turn_dispatches_test.log
State 3: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pF |-> 0]
/\ rev = {}
/\ tick = 0
/\ arr = [t1 |-> 1, f1 |-> 0, l2 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [t1 |-> "waiting", f1 |-> "absent", l2 |-> "absent"]
/\ sent = [t1 |-> {}, f1 |-> {}, l2 |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_turn_dispatches_test.log
tlc_test: PASS: found the expected violation: Invariant FreePoolNotIdle is violated
```

**`keepClass`** (`InheritsBetterClass`): f1 is reserved and t1 waits
(State 4); a message about iR joins t1 (`sent`, State 5), the state
where `InheritsBetterClass` fails (the PASS line).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_keep_class_test.log
State 4: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pF |-> 0]
/\ rev = {}
/\ tick = 0
/\ arr = [t1 |-> 2, f1 |-> 1, l2 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [t1 |-> "waiting", f1 |-> "reserved", l2 |-> "absent"]
/\ sent = [t1 |-> {}, f1 |-> {}, l2 |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_keep_class_test.log
State 5: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pF |-> 0]
/\ rev = {}
/\ tick = 0
/\ arr = [t1 |-> 2, f1 |-> 1, l2 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = TRUE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [t1 |-> "waiting", f1 |-> "reserved", l2 |-> "absent"]
/\ sent = [t1 |-> {"iR"}, f1 |-> {}, l2 |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_keep_class_test.log
tlc_test: PASS: found the expected violation: Invariant InheritsBetterClass is violated
```

**`hopelessHeld`** (`WaitingHopelessUntilReset`): at tick 1 t1 and f1
are reserved (State 5); l2 asks and the walk leaves it waiting (State
7); in the same window t1 goes from reserved to done without running
(State 8), the state where `WaitingHopelessUntilReset` fails (the PASS
line).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_hopeless_held_test.log
State 5: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pF |-> 0]
/\ rev = {}
/\ tick = 1
/\ arr = [t1 |-> 2, f1 |-> 1, l2 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [t1 |-> "reserved", f1 |-> "reserved", l2 |-> "absent"]
/\ sent = [t1 |-> {}, f1 |-> {}, l2 |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_hopeless_held_test.log
State 7: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pF |-> 0]
/\ rev = {}
/\ tick = 1
/\ arr = [t1 |-> 0, f1 |-> 0, l2 |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [t1 |-> "reserved", f1 |-> "reserved", l2 |-> "waiting"]
/\ sent = [t1 |-> {}, f1 |-> {}, l2 |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_hopeless_held_test.log
State 8: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pF |-> 0]
/\ rev = {}
/\ tick = 1
/\ arr = [t1 |-> 0, f1 |-> 0, l2 |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = TRUE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [t1 |-> "done", f1 |-> "reserved", l2 |-> "waiting"]
/\ sent = [t1 |-> {}, f1 |-> {}, l2 |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_hopeless_held_test.log
tlc_test: PASS: found the expected violation: Action property WaitingHopelessUntilReset is violated
```

**`exemptByArrival`** (`PriorityOrder`): p1 asks at tick 1 (State 3); at
tick 2 x2 asks after it (State 6) and is reserved while p1 waits (State
7).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_exempt_by_arrival_test.log
State 3: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {"iY"}
/\ tick = 1
/\ arr = [p1 |-> 1, x1 |-> 0, x2 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iX"}
/\ todo = <<"p1">>
/\ status = [p1 |-> "waiting", x1 |-> "absent", x2 |-> "absent"]
/\ sent = [p1 |-> {}, x1 |-> {}, x2 |-> {}]
/\ ws = {"p1"}
/\ top = {"iX"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_exempt_by_arrival_test.log
State 6: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {"iY"}
/\ tick = 2
/\ arr = [p1 |-> 1, x1 |-> 0, x2 |-> 2]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iX"}
/\ todo = <<"x2", "p1">>
/\ status = [p1 |-> "waiting", x1 |-> "absent", x2 |-> "waiting"]
/\ sent = [p1 |-> {}, x1 |-> {}, x2 |-> {}]
/\ ws = {"p1", "x2"}
/\ top = {"iX"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_exempt_by_arrival_test.log
State 7: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {"iY"}
/\ tick = 2
/\ arr = [p1 |-> 1, x1 |-> 0, x2 |-> 2]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iX"}
/\ todo = <<"p1">>
/\ status = [p1 |-> "waiting", x1 |-> "absent", x2 |-> "reserved"]
/\ sent = [p1 |-> {}, x1 |-> {}, x2 |-> {}]
/\ ws = {"p1", "x2"}
/\ top = {"iX"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_exempt_by_arrival_test.log
tlc_test: PASS: found the expected violation: Action property PriorityOrder is violated
```

**`oneExemptPerPool`** (`ExemptAdmitted`): x1 is reserved; p1 and x2
wait, p1 first (State 6); the walk holds pA on the pace line at p1
(`pblk`, State 7) and ends with x2 waiting (State 8).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_one_exempt_per_pool_test.log
State 6: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {"iY"}
/\ tick = 0
/\ arr = [p1 |-> 1, x1 |-> 0, x2 |-> 2]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iX"}
/\ todo = <<"p1", "x2">>
/\ status = [p1 |-> "waiting", x1 |-> "reserved", x2 |-> "waiting"]
/\ sent = [p1 |-> {}, x1 |-> {}, x2 |-> {}]
/\ ws = {"p1", "x2"}
/\ top = {"iX"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_one_exempt_per_pool_test.log
State 7: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {"iY"}
/\ tick = 0
/\ arr = [p1 |-> 1, x1 |-> 0, x2 |-> 2]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {"pA"}
/\ eff = {"iX"}
/\ todo = <<"x2">>
/\ status = [p1 |-> "waiting", x1 |-> "reserved", x2 |-> "waiting"]
/\ sent = [p1 |-> {}, x1 |-> {}, x2 |-> {}]
/\ ws = {"p1", "x2"}
/\ top = {"iX"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_one_exempt_per_pool_test.log
State 8: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {"iY"}
/\ tick = 0
/\ arr = [p1 |-> 1, x1 |-> 0, x2 |-> 2]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iX"}
/\ todo = <<>>
/\ status = [p1 |-> "waiting", x1 |-> "reserved", x2 |-> "waiting"]
/\ sent = [p1 |-> {}, x1 |-> {}, x2 |-> {}]
/\ ws = {}
/\ top = {"iX"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_one_exempt_per_pool_test.log
tlc_test: PASS: found the expected violation: Action property ExemptAdmitted is violated
```

**`queuedReRank`** (`TopServed`): rr asks and `top` becomes {"iB"}
(State 2); y asks after it (State 3); x asks (State 7) and is reserved
(State 8), and the walk blocks pA at y with rr still to walk (State 9).
x goes from reserved to done without running (State 11) and to absent
(State 12), and the run comes back to State 7, x asking again, with rr
and y waiting throughout and the order walked (`eff`) still {}.

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_queued_re_rank_test.log
State 2: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {}
/\ tick = 0
/\ arr = [x |-> 0, y |-> 0, rr |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = TRUE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [x |-> "absent", y |-> "absent", rr |-> "waiting"]
/\ sent = [x |-> {}, y |-> {}, rr |-> {}]
/\ ws = {}
/\ top = {"iB"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_queued_re_rank_test.log
State 3: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {}
/\ tick = 0
/\ arr = [x |-> 0, y |-> 2, rr |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<"y", "rr">>
/\ status = [x |-> "absent", y |-> "waiting", rr |-> "waiting"]
/\ sent = [x |-> {}, y |-> {}, rr |-> {}]
/\ ws = {"y", "rr"}
/\ top = {"iB"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_queued_re_rank_test.log
State 7: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {}
/\ tick = 1
/\ arr = [x |-> 3, y |-> 2, rr |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<"x", "y", "rr">>
/\ status = [x |-> "waiting", y |-> "waiting", rr |-> "waiting"]
/\ sent = [x |-> {}, y |-> {}, rr |-> {}]
/\ ws = {"x", "y", "rr"}
/\ top = {"iB"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_queued_re_rank_test.log
State 8: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {}
/\ tick = 1
/\ arr = [x |-> 3, y |-> 2, rr |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<"y", "rr">>
/\ status = [x |-> "reserved", y |-> "waiting", rr |-> "waiting"]
/\ sent = [x |-> {}, y |-> {}, rr |-> {}]
/\ ws = {"x", "y", "rr"}
/\ top = {"iB"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_queued_re_rank_test.log
State 9: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {}
/\ tick = 1
/\ arr = [x |-> 3, y |-> 2, rr |-> 1]
/\ blk = {"pA"}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<"rr">>
/\ status = [x |-> "reserved", y |-> "waiting", rr |-> "waiting"]
/\ sent = [x |-> {}, y |-> {}, rr |-> {}]
/\ ws = {"x", "y", "rr"}
/\ top = {"iB"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_queued_re_rank_test.log
State 11: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {}
/\ tick = 1
/\ arr = [x |-> 3, y |-> 2, rr |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = TRUE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [x |-> "done", y |-> "waiting", rr |-> "waiting"]
/\ sent = [x |-> {}, y |-> {}, rr |-> {}]
/\ ws = {}
/\ top = {"iB"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_queued_re_rank_test.log
State 12: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {}
/\ tick = 1
/\ arr = [x |-> 3, y |-> 2, rr |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = TRUE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [x |-> "absent", y |-> "waiting", rr |-> "waiting"]
/\ sent = [x |-> {}, y |-> {}, rr |-> {}]
/\ ws = {}
/\ top = {"iB"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_queued_re_rank_test.log
Back to state 7: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_queued_re_rank_test.log
tlc_test: PASS: found the expected violation: Temporal properties were violated
```

**`deadlockedNoBypass`** (`EmergencyServed`): w1 asks (State 3) and goes
from waiting to done (State 5); at tick 2 e1 asks with pA's reading 0
and waits (State 6), and the run stutters there (State 7).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_deadlocked_no_bypass_test.log
State 3: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {}
/\ tick = 1
/\ arr = [e1 |-> 0, w1 |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iE"}
/\ todo = <<>>
/\ status = [e1 |-> "absent", w1 |-> "waiting"]
/\ sent = [e1 |-> {}, w1 |-> {}]
/\ ws = {"w1"}
/\ top = {"iE"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_deadlocked_no_bypass_test.log
State 5: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {}
/\ tick = 2
/\ arr = [e1 |-> 0, w1 |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = TRUE
/\ pblk = {}
/\ eff = {"iE"}
/\ todo = <<>>
/\ status = [e1 |-> "absent", w1 |-> "done"]
/\ sent = [e1 |-> {}, w1 |-> {}]
/\ ws = {"w1"}
/\ top = {"iE"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_deadlocked_no_bypass_test.log
State 6: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0]
/\ rev = {}
/\ tick = 2
/\ arr = [e1 |-> 1, w1 |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {"iE"}
/\ todo = <<>>
/\ status = [e1 |-> "waiting", w1 |-> "done"]
/\ sent = [e1 |-> {}, w1 |-> {}]
/\ ws = {"e1"}
/\ top = {"iE"}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_deadlocked_no_bypass_test.log
State 7: Stuttering
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_deadlocked_no_bypass_test.log
tlc_test: PASS: found the expected violation: Temporal properties were violated
```

**`tokenNoRejudge`** (`EventuallyServed`): once small is done, pA and pB
read 1 (State 7); a token resets pB (State 8); large asks and the walk
leaves it waiting (State 11); a second token resets pA (State 12), and
the run stutters there (State 13).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_token_no_rejudge_test.log
State 7: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 1, pB |-> 1]
/\ rev = {}
/\ tick = 1
/\ arr = [small |-> 1, large |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = TRUE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [small |-> "done", large |-> "absent"]
/\ sent = [small |-> {}, large |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_token_no_rejudge_test.log
State 8: <TokenReset line 489, col 5 to line 494, col 44 of module admission_waiting_set>
/\ meter = [pA |-> 1, pB |-> 0]
/\ rev = {}
/\ tick = 1
/\ arr = [small |-> 1, large |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = TRUE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [small |-> "done", large |-> "absent"]
/\ sent = [small |-> {}, large |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 1
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_token_no_rejudge_test.log
State 11: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 1, pB |-> 0]
/\ rev = {}
/\ tick = 2
/\ arr = [small |-> 0, large |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [small |-> "done", large |-> "waiting"]
/\ sent = [small |-> {}, large |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 1
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_token_no_rejudge_test.log
State 12: <TokenReset line 489, col 5 to line 494, col 44 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {}
/\ tick = 2
/\ arr = [small |-> 0, large |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [small |-> "done", large |-> "waiting"]
/\ sent = [small |-> {}, large |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 2
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_token_no_rejudge_test.log
State 13: Stuttering
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_token_no_rejudge_test.log
tlc_test: PASS: found the expected violation: Temporal properties were violated
```

**`meterDrop`** (`HopelessUntilReset`): once small is done, pA and pB
read 1 (State 7); pA's reading falls to 0 (State 8), then pB's (State
9), in window 1 with no token (`tokens` 0).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_meter_drop_test.log
State 7: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 1, pB |-> 1]
/\ rev = {}
/\ tick = 1
/\ arr = [small |-> 1, large |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = TRUE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [small |-> "done", large |-> "absent"]
/\ sent = [small |-> {}, large |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_meter_drop_test.log
State 8: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 1]
/\ rev = {}
/\ tick = 1
/\ arr = [small |-> 1, large |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = TRUE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [small |-> "done", large |-> "absent"]
/\ sent = [small |-> {}, large |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_meter_drop_test.log
State 9: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {}
/\ tick = 1
/\ arr = [small |-> 1, large |-> 0]
/\ blk = {}
/\ window = 1
/\ pending = TRUE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [small |-> "done", large |-> "absent"]
/\ sent = [small |-> {}, large |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_meter_drop_test.log
tlc_test: PASS: found the expected violation: Action property HopelessUntilReset is violated
```

**`meterDrop` (`meter_drop_waiting.cfg`)**
(`WaitingHopelessUntilReset`): large asks with pA and pB at 1 (State 8)
and the walk leaves it waiting (State 9); pA's reading falls to 0 (State
10), then pB's (State 11), in window 1 with no token (`tokens` 0).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_meter_drop_waiting_test.log
State 8: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 1, pB |-> 1]
/\ rev = {}
/\ tick = 1
/\ arr = [small |-> 0, large |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<"large">>
/\ status = [small |-> "done", large |-> "waiting"]
/\ sent = [small |-> {}, large |-> {}]
/\ ws = {"large"}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_meter_drop_waiting_test.log
State 9: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 1, pB |-> 1]
/\ rev = {}
/\ tick = 1
/\ arr = [small |-> 0, large |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = FALSE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [small |-> "done", large |-> "waiting"]
/\ sent = [small |-> {}, large |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_meter_drop_waiting_test.log
State 10: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 1]
/\ rev = {}
/\ tick = 1
/\ arr = [small |-> 0, large |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = TRUE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [small |-> "done", large |-> "waiting"]
/\ sent = [small |-> {}, large |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_meter_drop_waiting_test.log
State 11: <Next line 572, col 12 to line 572, col 43 of module admission_waiting_set>
/\ meter = [pA |-> 0, pB |-> 0]
/\ rev = {}
/\ tick = 1
/\ arr = [small |-> 0, large |-> 1]
/\ blk = {}
/\ window = 1
/\ pending = TRUE
/\ pblk = {}
/\ eff = {}
/\ todo = <<>>
/\ status = [small |-> "done", large |-> "waiting"]
/\ sent = [small |-> {}, large |-> {}]
/\ ws = {}
/\ top = {}
/\ tokens = 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_meter_drop_waiting_test.log
tlc_test: PASS: found the expected violation: Action property WaitingHopelessUntilReset is violated
```

`meterDrop` is the control of F948's narrowing of the two hopeless
properties (russ, 2026-11-21, relayed by Main, row F1100): an entry may leave
hopeless only by a reset or a change of its claim, and a step that is
neither, here a reading that falls, is still caught.

The design with every property passes in `hopelessHeld`'s cell with l2
on its path to landing from the start (`CellReviewedR`), where once the
message gives t1 iR, l2 is an exempt launch of t1's item
(`admission_waiting_set_turns_exempt_test`):

```capture=docs/plan/notes/f1100-waiting-set/captures/work_admission_waiting_set_turns_exempt_test.log
tlc_test: PASS: no error found
```

**The order with nothing exempt.** With every exemption in the main
cell, an exempt entry may pass a paced one, so `PriorityOrder` there
checks little of the order itself.
`formal/MC_admission_waiting_set_unexempt.cfg` runs the design on the
main cell with nothing covered and nothing on a path to landing
(`CellCoversNone`, `CellReviewedNone`) and one window, under the
design cell's invariants and properties but `PassedServedAtReset`, which
one window leaves no reset to serve at. It failed first: t1, the
quota-control turn, waits on pA's pace line at tick 0; at tick 1 l2
(rank 1) asks, and the walk reserves l2 ahead of t1, which ranks as l2
does and asked first.

```capture=docs/plan/notes/f1100-waiting-set/captures/admission_waiting_set_unexempt_red.log
/\ todo = <<"l2", "t1">>
```

```capture=docs/plan/notes/f1100-waiting-set/captures/admission_waiting_set_unexempt_red.log
/\ status = [t1 |-> "waiting", l1 |-> "absent", l2 |-> "reserved", s1 |-> "absent"]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/admission_waiting_set_unexempt_red.log
Error: Action property PriorityOrder is violated.
```

`Request` ordered the walk with `Order(status', arr')`, whose ranks read
`Waiting`, the set before the request; quota-control work takes the best
rank waiting, so t1 missed l2's item. `Order` now judges each rank on
the set it orders (`ControlItemsIn`, `RankOfIn`, `ClassIn`, `Sorted`
take that set), and the cell passes, with the other cells:

```capture=docs/plan/notes/f1100-waiting-set/captures/admission_waiting_set_unexempt_test.log
tlc_test: PASS: no error found
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_admission_waiting_set_tokens_test.log
tlc_test: PASS: no error found
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_admission_waiting_set_order_test.log
tlc_test: PASS: no error found
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_admission_waiting_set_exempt2_test.log
tlc_test: PASS: no error found
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_admission_waiting_set_exempt2_cost_two_test.log
tlc_test: PASS: no error found
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_admission_waiting_set_emergency_test.log
tlc_test: PASS: no error found
```

A liveness counterexample needs much of the graph: before the pace
line and the reset were modeled, `hopelessBlocks`' target timed out at
the `short` timeout with 401 distinct states found. The run times below
are the six cells' runs at 8e01b63a7 (tree 3ad32540bd4a, kept as
`keep/f948-977-cells-run`), one uncached single-worker run each, in
`docs/plan/notes/f1100-waiting-set/captures/`, and `formal/BUILD.bazel`
sizes each target from them (the margin is below). `hopelessBlocks`
took 4 min 53 s
(`work_known_bug_admission_waiting_set_hopeless_blocks_test.log`), so it
is `medium` and `long` (900 s); `dropHopeless`, 31,106 distinct states
in 1 min 7 s
(`work_known_bug_admission_waiting_set_drop_hopeless_test.log`), is
`medium` and `moderate` (300 s). The held turn's cell, 28,032 distinct
states in 1 min 30 s (`work_admission_waiting_set_turns_test.log`,
above), is `medium` and `long`, and so is the re-rank cell, 71,088
distinct states in 2 min 37 s
(`work_admission_waiting_set_turns_rerank_test.log`). The cell with
nothing exempt, which checks liveness too, took 6 min 43 s
(`work_admission_waiting_set_unexempt_test.log`), and the design's cell,
78,723 distinct states in 11 min 53 s with one worker
(`work_admission_waiting_set_test.log`, above); both are `medium` and
`eternal` (3600 s).

```capture=docs/plan/notes/f1100-waiting-set/captures/work_admission_waiting_set_unexempt_test.log
Finished in 06min 43s at (2026-11-22 04:40:11)
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_admission_waiting_set_turns_rerank_test.log
Finished in 02min 37s at (2026-11-22 04:59:41)
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_hopeless_blocks_test.log
Finished in 04min 53s at (2026-11-22 04:30:44)
```

```capture=docs/plan/notes/f1100-waiting-set/captures/work_known_bug_admission_waiting_set_drop_hopeless_test.log
87439 states generated, 31106 distinct states found, 7508 states left on queue.
Finished in 01min 07s at (2026-11-22 04:32:34)
```

The `short` timeout's run of `hopelessBlocks`, before the pace line and
the reset were modeled:

```capture=docs/plan/notes/f1100-waiting-set/captures/known_bug_admission_waiting_set_hopeless_blocks_test_short_timeout.log
//formal:known_bug_admission_waiting_set_hopeless_blocks_test           TIMEOUT in 60.3s
```

The margin: each of these six cells is listed in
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
came first for the design cell, and failed before the table listed it:

```capture=docs/plan/notes/f1100-waiting-set/captures/red_dcfs_modules_test.log
AssertionError: (85678, 462.0, 1) != None
```

`TlcTimeoutBudgetTest.test_the_waiting_set_liveness_cells_are_measured`
came first for `hopelessBlocks` and `dropHopeless`, and failed before the
table listed them:

```capture=docs/plan/notes/f1100-waiting-set/captures/red_liveness_dcfs_modules_test.log
AssertionError: (78336, 127.0, 1) != None
```

The reset tokens and the order fix changed three of those runs and
added the turns cell, and the tests pinned the new runs first, failing
on the table's old rows:

```capture=docs/plan/notes/f1100-waiting-set/captures/red_tokens-dcfs_modules_test.log
AssertionError: Tuples differ: (87953, 500.0, 1) != (85678, 462.0, 1)
```

```capture=docs/plan/notes/f1100-waiting-set/captures/red_tokens-dcfs_modules_test.log
AssertionError: Tuples differ: (87527, 237.0, 1) != (78336, 127.0, 1)
```

```capture=docs/plan/notes/f1100-waiting-set/captures/red_tokens-dcfs_modules_test.log
AssertionError: (16222, 57.0, 1) != None
```

The arrivals of recurring work and the items a turn serves changed
all five runs again, and the tests pinned the new runs first, failing on
the table's rows:

```capture=docs/plan/notes/f1100-waiting-set/captures/red_arrivals-dcfs_modules_test.log
AssertionError: Tuples differ: (78723, 446.0, 1) != (87953, 500.0, 1)
```

```capture=docs/plan/notes/f1100-waiting-set/captures/red_arrivals-dcfs_modules_test.log
AssertionError: Tuples differ: (78439, 186.0, 1) != (87527, 237.0, 1)
```

```capture=docs/plan/notes/f1100-waiting-set/captures/red_arrivals-dcfs_modules_test.log
AssertionError: Tuples differ: (28032, 78.0, 1) != (16222, 57.0, 1)
```

```capture=docs/plan/notes/f1100-waiting-set/captures/red_arrivals-dcfs_modules_test.log
AssertionError: (42613, 254.0, 1) != None
```

F948's model moved the six runs' seconds, and dropHopeless' distinct
states from 29,705 to 31,106; the other five reach the same states.
The tests pinned the new runs first, each in its own test, and each of
the six failed on the table's old row (`measured-982-red.log`, run at
3cbe16363, the pins of 3c2afed8e, now d7ebf4dc0 with the same tree,
with the liveness cells' test split in two, tree b03c831d2a0c, kept as
`keep/f948-982-split-red-run`). dropHopeless:

```capture=docs/plan/notes/f1100-waiting-set/captures/measured-982-red.log
AssertionError: Tuples differ: (31106, 67.0, 1) != (29705, 65.0, 1)
```

The design cell:

```capture=docs/plan/notes/f1100-waiting-set/captures/measured-982-red.log
AssertionError: Tuples differ: (78723, 713.0, 1) != (78723, 446.0, 1)
```

hopelessBlocks:

```capture=docs/plan/notes/f1100-waiting-set/captures/measured-982-red.log
AssertionError: Tuples differ: (78439, 293.0, 1) != (78439, 186.0, 1)
```

The turns cell:

```capture=docs/plan/notes/f1100-waiting-set/captures/measured-982-red.log
AssertionError: Tuples differ: (28032, 90.0, 1) != (28032, 78.0, 1)
```

The re-rank cell:

```capture=docs/plan/notes/f1100-waiting-set/captures/measured-982-red.log
AssertionError: Tuples differ: (71088, 157.0, 1) != (71088, 158.0, 1)
```

The cell with nothing exempt:

```capture=docs/plan/notes/f1100-waiting-set/captures/measured-982-red.log
AssertionError: Tuples differ: (42613, 403.0, 1) != (42613, 254.0, 1)
```

An earlier red at 3c2afed8e (`measured-977-red.log`) held both liveness
pins in one test, so dropHopeless' never failed behind hopelessBlocks';
its header has no clean marker, as it was taken without the suffix
that records formal/ clean.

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
- **More than two windows.** One reset is enough to show a passed entry
  served at it; `PassedServedAtReset` lets an entry wait on in the last
  window only if it is hopeless there.

## What deferred_launch.py becomes

**Goes:**

- The records (`tools/agents/deferred_launch.py:defer`,
  `tools/agents/deferred_launch.py:update_reason`, the files under
  `~/.cache/dcfs/deferred-launches`): a refused launch is an entry of
  the set in the reservation ledger. From plan item 3 admission's
  refusal is an entry of the set and leaves no record. Two writers still
  leave records: `tools/agents/screen_driver.py:chain_launcher`, for a
  screen held until a time and for one behind a deferred launch on its
  buckets, until plan item 4 makes a screen an entry; and foreman.py's
  own capacity refusals (the rows whose F1217 column reads "moves" in
  "foreman.py's refusals", below), whose records go in plan item 5,
  after row F1217 moves those checks into admission.
- The records' retry, with these two parts. The set's entries use
  neither, from plan item 3; the records' retry keeps both (the one
  start per bucket, `CLAIM_SECONDS`, `tried_at`, `tried_state` and the
  rotation) until plan item 5 removes it.
  - The one start per bucket (`tools/agents/deferred_launch.py:_try`'s
    `started`): the walk counts the reservations it has made, so it can
    admit as many as fit.
  - `CLAIM_SECONDS`, `tried_at` and `tried_state`, and the rotation of
    records refused with an unchanged view: an admitted entry is
    reserved in the decision's transaction, so it cannot be started
    twice and is never re-asked; a refused one is asked again only by
    an event.

  The records' retry has a head-of-line limit that the set must not
  inherit. A sweep tries at most one record per bucket (how it chooses
  is `tools/agents/deferred_launch.py:sweep` and its docstring), so
  while other jobs change the pool's view between sweeps the same head
  is tried every time, whatever refused it, and the records behind it
  that share a bucket with it are not tried. A head refused for a
  reason of its own (its points, its model) then holds back every
  record behind it on its pools. The set's walk judges every waiting
  entry at each decision (`WalkStep`). A hopeless entry blocks no pool
  (`Blocks`) and is served at the reset (`PassedServedAtReset`), and an
  entry the walk leaves waiting is refused itself or behind a blocker
  that still waits and that it does not pass (`ServedWhenFits`). An
  entry that can still fit before the reset does hold its pools for the
  entries after it: that is the order, which keeps a large job from
  being passed for ever, and it does not depend on how often the pool
  changes.
- `STATE.deferred` as a separate queue, in plan item 4: a drainer's
  refused turn is an entry of kind `turn`, and
  `tools/agents/dashboard_lanes.py:sweep_deferred`'s wake-up of every
  deferred coordinator becomes the starter's start of the admitted ones.

**Stays:**

- A starter of admitted entries: `sweep` becomes "run Decide, then
  start each entry the decision reserved" (a launch's argv, with its
  reservation id, from plan item 3; a turn's drainer and a screen, from
  plan item 4), and, from plan item 3 until plan item 5 removes them,
  retry the deferred records as today (the one start per bucket,
  `CLAIM_SECONDS`, `tried_at`, `tried_state` and the rotation, above).
  A start that fails releases the reservation, which is the next event.
- `list` and `cancel`, as views of the set, from plan item 3: `list`
  reads the waiting entries in order with the reason each is refused or
  blocked (and by which entry); `cancel ID` removes an entry, which is
  an event. Until plan item 5 they also show and cancel the records.
- `idle_pools` (F971), reading the set from plan item 3, and the records
  as well until plan item 5.
- The chain funding's demand (`tools/agents/admission.py:_chain_demand`,
  which `chain_funding` calls for `_chain_holds`; it orders the chains by
  each record's `launcher_class` and `since`): it reads the set's waiting
  launches from plan item 3, so a refusal that leaves no record is still
  funded, and the records too until plan item 5.
- A screen's wait behind launches on its buckets
  (`tools/agents/screen_driver.py`, "behind the deferred launches"): from
  plan item 3 it counts the set's waiting launches on its buckets as
  well as the records. From plan item 4 a screen is an entry, which the
  walk's order puts behind the set's launches, and the check counts the
  records only, which by then are foreman.py's capacity refusals': while
  one is on a screen's buckets, the screen still waits behind it. Plan
  item 5 removes the check with the records.
- `launcher_class` and the notify command, as fields of the entry, from
  plan item 3.
- The start of queued free-pool work ("A held turn and a free pool",
  above), in plan item 4: an entry queued by a coordinator's turn,
  started by the starter when a decision admits it, with no turn.

**foreman.py's exit 4** then means "your job is in admission's waiting
set as entry ID; it starts when a decision admits it, and you are told
through the notify command": from plan item 3 for admission's refusal,
and for foreman.py's own capacity refusals (the rows whose F1217 column
reads "moves" in "foreman.py's refusals", below) once row F1217 has
moved them into admission (until then they leave a record, retried as
above). A screen that `tools/agents/screen_driver.py:chain_launcher`
defers without asking foreman also leaves a record until plan item 4.
The launcher's handling is unchanged. Exit 2 stays a refusal for good
(the exit 2 rows of "foreman.py's refusals").

**Plan item 3's three gaps, and Main's rulings.** The end state has one
mechanism and no deferred records: russ's question that started this
row was "If admission correctly accounts, why have a held-launch queue
at all?" Plan item 3 is a step toward it, with its end fixed (Main):

- *foreman.py's own capacity checks.*
  `tools/agents/foreman.py:run_foreman` defers on refusals that are not
  admission's: the rows whose F1217 column reads "moves" in
  "foreman.py's refusals", below. Ruling: in plan item 3 the set takes
  only admission's refusal, and deferred records stay for foreman's own
  checks (and for `chain_launcher`'s screens until plan item 4). Those
  checks are pool readings, which are admission's to judge (Main's
  ruling of 2026-11-22), so row F1217 moves them into admission as
  pools, model first. Plan item 5 then removes the deferred records and
  the starter's retry of them (the held-launch sweep); F1217 is its
  prerequisite.
- *A job of two models.* An orchestrator job asks admission about its
  worker's model and its review's
  (`tools/agents/foreman.py:admission_refusal`). Ruling: one entry per
  job, carrying every model of the job, admitted all at once. In the
  model an entry draws a set of pools (`PoolsOf`) and is admitted only
  when every one allows it (`AllowedBy`), so the job is one entry whose
  pools are both models' pools. The model's cost does not map yet. It
  is one number per entry (`CostOf[e]`, which `P` passes to every
  pool), while the code prices each pool by its own bound
  (`tools/agents/admission.py:_price_pool`), so a job of two models
  charges each pool its model's bound, and both bounds on a pool both
  models draw. The model therefore changes first: a cost per entry and
  pool, with a cell where a two-model entry's costs differ by pool.
- *A reservation id for foreman.* Ruling: plan item 3 adds
  `--reservation-id` to foreman.py, and the starter releases a
  reservation when one of foreman's later checks refuses the job after
  admission reserved it. The model has that release: `Fail` takes a
  reserved entry to done without a start, and the release is an event.
  F1217 removes the later capacity refusals, and this release path
  shrinks with them; it stays for the rows of "foreman.py's refusals"
  that end in "stays", and the paragraph after the table says which
  rows follow a reservation on each path.

**foreman.py's refusals.** One row for each site in
`tools/agents/foreman.py` where a launch ends before its job starts,
from the top of `main` and then of `run_foreman`, in the order they run
(the record's cancellation inside `refuse_capacity` comes with any exit
4 row, and is listed first of `run_foreman`'s), as the code at d90eb1dae
does. A row is named by its function, call or helper, and by the
message it prints where two rows share one. Exit 4 means a deferred
launch, which leaves a record (`refuse_capacity`); with `--no-defer`
(no deferred directory) every exit 4 is exit 2. A run a sweep started
rewrites its own record (`refuse_capacity`, through
`deferred_launch.update_reason`) and writes no new one. A run a sweep
started also drops its record (`drop_deferred_record`) on every exit 2
row but `parse_args`, the `parser.error` rows and `--detach` inside a
lane sandbox: `early_refusal` drops it for `lane_argument_problem`,
`deciding_refusal`, no model and `f_number_problem`, `main`'s
`--detach` path for its `BranchHasCommitsError`, and `main` after any
exit of `run_foreman` but 4. "Admission" is foreman's call into
admission.py, one `check` per distinct model of the job
(`admission_refusal`, called from `run_foreman`), each reserving in its
own transaction; a row marked "the call" is one of those checks
refusing.

| Site | Exit | Admission | Record | F1217 | Ends in |
|---|---|---|---|---|---|
| `main`: `parser.parse_args`, an unknown flag or a bad value | 2 | before | no | no | stays |
| `main`: `parser.error`, "--backend api needs --model api/MODEL[#EFFORT]" | 2 | before | no | no | stays |
| `main`: `lane_argument_problem` (`early_refusal`) | 2 | before | no | no | stays |
| `main`: `parser.error`, "--lane-sandbox on needs a launcher to trust" | 2 | before | no | no | stays |
| `main`: `parser.error`, "--deciding-review needs --read-only" | 2 | before | no | no | stays |
| `main`: `deciding_refusal` (`early_refusal`) | 2 | before | no | no | stays |
| `main`: "no default model: pass --model" (`early_refusal`) | 2 | before | no | no | stays |
| `main`: `f_number_problem` (`early_refusal`) | 2 | before | no | no | stays |
| `main`: the `parser.error` calls of flags that do not go together, from "--effort needs the claude backend" to "expected branch and prompt_file after the lane" | 2 | before | no | no | stays |
| `main`: `parser.error`, "a foreman session must start runs with --detach" | 2 | before | no | no | stays |
| `main`: "--detach inside a lane sandbox is refused" | 2 | before | no | no | stays |
| `main`: `--detach`, `check_git_branch`'s `BranchHasCommitsError` | 2 | before | no | no | stays |
| `refuse_capacity`: a sweep's run whose record was cancelled, at an exit 4 (`deferred_launch.update_reason`) | 2 | any | no | no | plan item 5 |
| `run_foreman`: "--review-backend opencode needs --review-model" | 2 | before | no | no | stays |
| `run_foreman`: "an agy review of a claude or opencode worker needs --review-model" | 2 | before | no | no | stays |
| `brief_main_target` | 2 | before | no | no | stays |
| `main_checkout_dirt` | 2 | before | no | no | stays |
| `inside_sandbox_refusal` | 2 | before | no | no | stays |
| `lane_sandbox_flags` | 2 | before | no | no | stays |
| `paid_api_refusal` | 2 | before | no | no | stays |
| the API route: `api_conflict`, `api.refusal` | 2 | before | no | no | stays |
| OpenRouter: "OpenRouter balance is below the $10 floor", "OpenRouter spent more than $5 today (UTC)" (`router_full`) | 4 | before | yes | moves | plan item 5 |
| OpenRouter: "OpenRouter model has no output price", "OpenRouter output price exceeds $2/million" (`router.OUTPUT_CAP`, without `--allow-expensive`) | 2 | before | no | no | stays |
| OpenRouter: "cannot read OpenRouter meter or prices", or `router.OpenrouterMeterError` | 2 | before | no | no | stays |
| DeepSeek: "DeepSeek balance ... cannot cover this job's expected cost" (`router.deepseek_job_cost`) | 4 | before | yes | moves | plan item 5 |
| DeepSeek: "cannot read DeepSeek meter", or `router.OpenrouterMeterError` | 2 | before | no | no | stays |
| `admission_refusal`, admission's exit 1: a full pool or a model mark (`CapacityRefusal`) | 4 | the call | yes | no | plan item 3 (an entry, no record) |
| `admission_refusal`, not capacity: admission's exit 3 (`NOT_CAPACITY`: no answer, a poisoned or spent API ledger, an `api/` model of no pool) or another non-zero exit; a timeout or a command that cannot run; exit 0 without `admitted:` | 2 | the call | no | no | stays |
| `cloudflare_refusal` | 4 | after | yes | moves | plan item 5 |
| `cloudflare_refusal`, no answer (`is_no_answer`) | 2 | after | no | no | stays |
| the opencode-go job cap (`running_go_jobs`, `GO_MAX_JOBS`) | 4 | after | yes | moves | plan item 5 |
| the quota meters (`claude_quota_refusal`, `quota_refusal`, `go_quota_refusal`, `plus_quota_refusal`) | 4 | after | yes | moves | plan item 5 |
| a quota meter unread ("cannot read", `is_no_answer`) | 2 | after | no | no | stays |
| the Go reserve (`go_reserve_refused`) | 4 | after | yes | moves | plan item 5 |
| the Go reserve unread ("cannot read the Go reserve") | 2 | after | no | no | stays |
| `run_foreman`: a sweep's run whose record was cancelled, all checks passed (`deferred_launch.remove`) | 2 | after | no | no | plan item 5 |
| `setup_git_branch`, `BranchHasCommitsError` | 2 | after | no | no | stays |

Which rows follow a reservation depends on the path. On a direct request
at d90eb1dae, a row before admission's call reserves nothing. A row at
the call follows a reservation for each model of the job whose check
admitted before the one that refused and that has a live charge (a pool
charge above zero whose window has not ended:
`tools/agents/admission_reservations.py:Ledger.reserve` makes none
otherwise for a key with no waiting entry, which a direct check is), and
a row after it follows one for each admitted model that has a live
charge. Those reservations have no holder: foreman's check goes to
`tools/agents/admission.py:_check`, without `--join-set`, which reserves
with none (`tools/agents/admission_reservations.py:Ledger.reserve`
records a holder only for a waiting entry), `Ledger.release_dead` skips
them, and foreman.py makes no `reservation-complete` or `start-failed`
call. So each such charge is held until its window ends
(`Ledger.reconcile`): quota reserved and never spent, and for a job of
two models a refused review keeps the worker's reservation, if it has a
live charge. Row F1226 is that defect, and plan item 3 closes it, test
first: foreman.py fails every reservation it holds when it refuses after
the call (a model with no live charge holds none), as "A job of two
models" rules (one entry per job, admitted all at once). The model has
no such path (a job is one entry reserved on all its pools at once, and
`Fail` releases every pool), so it needs no change first. On a job the
starter started (with the `--reservation-id` that plan item 3 adds to
foreman.py), the starter made the job's one reservation before it ran
foreman, so every row follows it: a refusal there is a start that fails,
and the starter releases the reservation. F1217 moves the rows whose
F1217 column reads "moves" into admission; the rows that end in "stays"
keep that release.

On a direct request F1226 is closed: `admission.py reservation-failed`
fails the given reservations in one transaction and claims and walks
nothing, `Fail` as an event (Main's ruling, 2026-11-22, not russ's words),
and `foreman.py:Unstarted` is the cleanup of the admitted-but-not-started
state: every way out of `run_foreman` before the journal's "admit", a
refusal, a check that gave no answer, an exception, an exit or an
interrupt, releases what the checks took or may have taken. Foreman names
each check's reservation before it asks, so a check that reserved and then
failed or timed out is released too. A release that fails, by its exit or
by an exception, is said and does not replace an exception being unwound.
The tests pin each of these: a refusal after an admitted check, an
injected exception, exit and interrupt before the start, none after it, a
later model's refusal, a check that crashed, hung or did not say
`admitted:`, and a release refused, unrunnable or raising. They fail first,
at a1467353c (`refs/keep/f1226-tests-a1467353c`), in
`captures/f1226_red.log`; there foreman passed no `--reservation-id`, so
the exception's test found no key to release:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1226_red.log
    self.assertNotIn(None, ids)
AssertionError: None unexpectedly found in [None]
```

The same tests on a cleanup whose release is not guarded, at 8c1192560
(`refs/keep/f1226-mutants-8c1192560`), in `captures/f1226_mutant_red.log`,
fail where the release's exception replaces the injected one:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1226_mutant_red.log
RuntimeError: injected

During handling of the above exception, another exception occurred:
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1226_mutant_red.log
    raise ValueError("release broke")
ValueError: release broke
```

With the cleanup (2664d0576, `refs/keep/f1226-fix-2664d0576`), in
`captures/f1226_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1226_green.log
Executed 4 out of 4 tests: 4 tests pass.
```

**Admission's refusal as an entry (plan item 3, slice A3).** The row
`admission_refusal`, admission's exit 1, now ends in an entry and no
record. A run that may wait (one with a deferred directory, so not
`--no-defer`) and is not a sweep's (no `--deferred-id`) joins the set
once for the job, `tools/agents/foreman.py:admission_join`: one
`check --join-set` of every model of the job, asked with the flags of
the checks (`tools/agents/foreman.py:_check_command`), and `--launch`,
the record's fields less its id, reason, entries, pools and times
(`tools/agents/deferred_launch.py:launch_object`). The join's exit 1 is
`foreman: waiting as entry ID` and exit 4, with no record; its exit 0,
the decision admitting the job at once, hands the reservation to the
run's `Unstarted` and the run goes on. A sweep's run of a record keeps
the record path (`refuse_capacity`) until plan item 5. A run the starter
started carries `--reservation-id`, makes no check (its `--detach`
parent only stamps itself as the holder, "The foreman's stamp" above),
and holds the reservation in an `Unstarted` opened when `run_foreman`
starts, so
every way out of `run_foreman` before the job starts, a refusal before
admission's call or after it, or an exception, releases it as a failed
start; main's rows before `run_foreman` exit 2 and leave
the release to the starter, which sees the exit. A record such a row
leaves has no `--reservation-id`
(`tools/agents/foreman.py:restart_argv`), so its re-run asks admission
again rather than run on the released reservation (Main's, 2026-11-23,
row F1100, not russ's words). The starter itself is
slice B, and A3 lands with it (Main's ruling of 2026-11-23, row F1100,
not russ's words): without it nothing starts an admitted entry.

**A join that gives no answer.** Its transaction may have committed: the
entry may wait, or be reserved for the joiner, and the launcher must not
be told "refused" of a job that will run (Main's, 2026-11-23, row F1100,
not russ's words). Releasing and then cancelling
lets a decision reserve the entry between the two; cancelling and then
releasing lets a starter
reserve it before the cancel, which misses it, and start it after the
release, which fails a reservation the starter holds.
`formal/admission_join_withdraw.tla` has both as known bugs and the
design, `Withdraw`, as one transaction (Main's, 2026-11-23, row F1100,
not russ's words): `admission.py cancel ID` removes the entry when it
waits or is reserved with no holder or with the caller as holder
(`tools/agents/admission_reservations.py:Ledger.withdraw`), and exits 4,
leaving it, when another process holds its reservation and so starts it.
Foreman then exits 2, refused, or 4, waiting as the entry, and releases
nothing; when the cancel gives no answer it exits 3, which claims
neither, and says that `admission.py waiting` lists the entry while it
waits (`docs/rules/process/fail-no-answer.md`). An exception in the join
withdraws the entry before it goes on. In
`captures/f1100_a3_withdraw_model.log`, at 1d53d5e61, the design holds:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_withdraw_model.log
28 states generated, 18 distinct states found, 0 states left on queue.
```

and cancelling first fails `RefusedNeverServed` by that trace:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_withdraw_model.log
State 5: <Cancel line 98, col 11 to line 103, col 39 of module admission_join_withdraw>
/\ jpc = "cancelled"
/\ spc = "done"
/\ started = TRUE
/\ told = "none"
/\ k = "theirs"
```

The tests fail first, at 43b776446, in `captures/f1100_a3_red.log`: the
model's three cells, which have no spec yet, the new tests and no other,
as here, where admission's refusal still left a record and cancel
removed only a waiting entry:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_red.log
    self.assertEqual(records, [])
AssertionError: Lists differ: [{'argv': ['foreman.py', '--model', 'm'], [486 chars]18'}] != []
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_red.log
    self.assertEqual(self.command("cancel", key), (0, "", ""), key)
AssertionError: Tuples differ: (1, '', '') != (0, '', '')
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_red.log
Executed 2 out of 5 tests: 3 fail to build and 2 fail locally.
```

With the model and the code (481441562), the cells, foreman's and
admission's tests and those of the readers of records and verdicts, in
`captures/f1100_a3_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_green.log
Executed 9 out of 9 tests: 9 tests pass.
```

The captures name 43b776446, 1d53d5e61 and 481441562, kept as
`refs/keep/f1100-a3-fix-43b776446`, `refs/keep/f1100-a3-fix-1d53d5e61`
and `refs/keep/f1100-a3-fix-481441562`: the branch's first three
commits have their trees, with messages that quote these captures.

**A served entry.** That model left out the ways the starter's
reservation goes after the start: a start that fails is released (the
start-failed event, or the run's own release when a later check refuses
it, and the job waits as a deferred record), the holder's end releases it
(`tools/agents/admission_reservations.py:Ledger.release_dead`), or it
completes. A withdraw after that found nothing, and foreman told the
launcher "refused" of a job that ran. Main's choice, 2026-11-23, row
F1100, not russ's words: the ledger marks every key a decision
reserves, and the withdraw answers "served" from that mark in its own
transaction, so the common true refusal, a join that never committed,
stays exact. The model gains `End` and the mark: Variant "withdraw",
with no mark, is now a known bug, and Variant "tombstone" is the design.
A decision's `Ledger.reserve`
writes the mark (`served`, the key to the time it ends), kept to the
latest window end of the key's charges and at least `EVENT_RETENTION`.
The floor is not a chosen wait: a charge's window may end inside the
join's own no-answer window (up to `foreman.EXTERNAL_TIMEOUT_S` before
its withdraw), and a mark dropped there would bring back the false
refusal; `EVENT_RETENTION`, an existing bound, is far past it (Main's,
2026-11-23, row F1100, not russ's words). `Ledger.withdraw` answers
"served" for a marked key with no open reservation, and
`admission.py cancel` exits 5 (`SERVED`), on which foreman exits 4,
waiting. Cancel reads its caller under
`--running-from-proc`, which foreman passes as its checks do, and a
caller that has gone holds nothing; a withdraw that raises in the join's
cleanup is said on stderr, and the join's own error goes on. Such a run
asks once, by its join, so no check of its own holds a reservation
before the join (`foreman_test.py`,
`test_a_job_of_two_models_joins_once_with_both`, wants that one call).

A withdraw that removes K drops its mark, as `Ledger.withdraw` does, and
one that leaves K keeps it. The arms of the model's `Withdraw` are
disjoint: the mark answers only for a K that is gone or completed
(`Ended`), never for one the withdraw can remove.

The model's tests fail first, at 2a599b7f2, in
`captures/f1100_a3_served_model_red.log`: the no-mark cell finds no
violation, and the design's cell names a variant the spec does not have:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_served_model_red.log
tlc_test: FAIL: expected TLC to report a violation (exit status 12 or 13), got 0
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_served_model_red.log
Error: Assumption line 36, col 8 to line 36, col 62 of module admission_join_withdraw is false.
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_served_model_red.log
Executed 4 out of 4 tests: 2 tests pass and 2 fail locally.
```

At a719b4cd8, in `captures/f1100_a3_served_model_green.log`, the design
holds:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_served_model_green.log
38 states generated, 24 distinct states found, 0 states left on queue.
```

and the withdraw with no mark tells "refused" of a job that ran and
completed:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_served_model_green.log
State 5: <End line 104, col 8 to line 107, col 55 of module admission_join_withdraw>
/\ jpc = "lost"
/\ spc = "done"
/\ started = TRUE
/\ told = "none"
/\ k = "completed"
/\ marked = TRUE

State 6: <Withdraw line 114, col 13 to line 125, col 41 of module admission_join_withdraw>
/\ jpc = "done"
/\ spc = "done"
/\ started = TRUE
/\ told = "refused"
/\ k = "completed"
/\ marked = TRUE
```

The code's tests fail first, at d40340363, in
`captures/f1100_a3_served_red.log`: cancel of a served key exits 1, and
foreman exits 3 on the fake's exit 5:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_served_red.log
AssertionError: Tuples differ: (1, '') != (5, '')
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_served_red.log
AssertionError: Tuples differ: (3, []) != (4, [])
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_served_red.log
Executed 2 out of 2 tests: 2 fail locally.
```

With the code, at 47847ccbf, in `captures/f1100_a3_served_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_served_green.log
Executed 2 out of 2 tests: 2 tests pass.
```

These captures name 2a599b7f2, a719b4cd8, d40340363 and 47847ccbf, kept
as `refs/keep/f1100-a3-cap-2a599b7f2`, `refs/keep/f1100-a3-cap-a719b4cd8`,
`refs/keep/f1100-a3-cap-d40340363` and
`refs/keep/f1100-a3-cap-47847ccbf`: the branch's model tests, model, code
tests and code commits have their trees, with messages that quote these
captures.

**A join that exits 1.** Python exits 1 on an uncaught exception too,
which may come before the join's transaction commits, so an exit 1 alone
does not say the job waits (Erlang's, 2026-11-27, row F1100, not russ's
words). Foreman reads
a join as waiting only when a line of its stderr starts with admission's
own `admission: waiting as entry KEY: `, wherever it falls, since the
decision of the whole set may print a line of its own first
(`admission._waiting_context`, a chain file it cannot read); any other
exit 1 is no answer, and the join is withdrawn as on the other no-answer
exits. A cancel's exit 1 says the entry is gone only with admission's
line `admission: entry KEY is gone: `, for the same reason. The tests of a
served mark kept past `EVENT_RETENTION` to its charges' latest window
end, and of a reservation its holder's end released, pass on the code as
it was; the test of a join that raises fails first, at b9f488210, in
`captures/f1100_a3_join_raise_red.log`, where foreman exits 4 (waiting)
where the entry should be withdrawn and the run refused, exit 2; Bazel
took admission's test's result from its cache:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_join_raise_red.log
AssertionError: Tuples differ: (4, []) != (2, [])
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_join_raise_red.log
Executed 1 out of 2 tests: 1 test passes and 1 fails locally.
```

With the code, at 27917db7d, the cells, foreman's and admission's tests
and those of the readers of records and verdicts pass, in
`captures/f1100_a3_join_raise_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_join_raise_green.log
Executed 10 out of 10 tests: 10 tests pass.
```

The test of the served mark's window holds the window's end: with
`Ledger.reserve` changed to keep the mark only to `now + EVENT_RETENTION`
(the charges' window ends dropped from its `max`,
`captures/f1100_a3_mark_window_mutant.diff`), the same tree fails it, in
`captures/f1100_a3_mark_window_mutant.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_mark_window_mutant.log
AssertionError: 'k' not found in {}
```

The tests of a join that says a line before its waiting line, of a cancel
that exits 1 without admission's line, and of admission's cancel saying an
entry it finds nowhere is gone fail first, at 9d7d70bb8, in
`captures/f1100_a3_line_red.log`: the join is refused (exit 2) where it
should wait (exit 4), the cancel's exit 1 refuses where it is no answer
(exit 3), and admission's cancel says nothing:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_line_red.log
AssertionError: Tuples differ: (1, '', '') != (1, '', 'admission: entry k is gone: not waiting, reserved or served\n')
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_line_red.log
AssertionError: Tuples differ: (2, []) != (3, [])
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_line_red.log
AssertionError: Tuples differ: (2, []) != (4, [])
```

With the code, at 9ea423ea4, they pass with the cells, foreman's and
admission's tests and those of the ledger, the deferred launch and the
dashboard, in `captures/f1100_a3_line_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_line_green.log
Executed 9 out of 9 tests: 9 tests pass.
```

These captures ran with `--test_summary=short`, so their bodies hold
Bazel's line for each target, as do `captures/f1100_a3_green.log` and
`captures/f1100_a3_served_green.log`, run again at 481441562 and
47847ccbf for those lines. They name b9f488210, 27917db7d, 9d7d70bb8 and
9ea423ea4, kept as `refs/keep/f1100-a3-cap-b9f488210`,
`refs/keep/f1100-a3-cap-27917db7d`, `refs/keep/f1100-a3-cap-9d7d70bb8`
and `refs/keep/f1100-a3-cap-9ea423ea4`: the branch's tests, README and
code commits have their trees, with messages that quote these captures.

**A reservation of no pool, and the starter's from the run's start.** A
model of no pool is admitted with no slot and no charge, and
`Ledger.reconcile` dropped such an open set reservation in the decision's
own transaction, with its launch and holder: a withdraw then answered
"served" for a job nothing would start, and no starter could claim it.
It now keeps every open set reservation until a withdraw, a failure,
`release_dead` or completion ends it. A run the starter started held its
reservation only from admission's block, so a refusal or an exception
before it left the reservation held to its window's end; `run_foreman`
now takes it when it starts. The tests fail first, at 43ee182e3, in
`captures/f1100_a3_held_red.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_held_red.log
AssertionError: Tuples differ: (5, '', 'admission: entry mine was served [44 chars]e\n') != (0, '', '')
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_held_red.log
AssertionError: Lists differ: [] != [['K']]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_held_red.log
Executed 3 out of 3 tests: 3 fail locally.
```

With the code, at 27c392299, they pass with the cells and the deferred
launch's and dashboard's tests, in `captures/f1100_a3_held_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_held_green.log
Executed 9 out of 9 tests: 9 tests pass.
```

They are kept as `refs/keep/f1100-a3-cap-43ee182e3` and
`refs/keep/f1100-a3-cap-27c392299`, the trees of the branch's tests and
code commits for them.

**The join's Weakens judgments.** russ judged the two `Weakens:` reasons
of the join's commits: "Accept both" (russ, 2026-11-27, relayed by Main,
row F1100).
They are the commit that replaces the test of a capacity refusal
deferred as a record with the waiting set's join and its test, and the
commit that changes only test docstrings. The judgment holds for those
reasons whatever the commits' hashes.

Main judged the `Weakens:` reason of the code commit that splits two test
docstrings, renames a test's call of `launch_argv` to `restart_argv` and
passes `release_dead` the function `no_running_keys` for `set`:

Weakens-judged: fdeea62b5 (Main, 2026-11-27: accepted: docstring splits
and renames; no assertion removed or loosened)

The judged commit is kept as `refs/keep/f1100-a3-judged-fdeea62b5`; the
judgment holds for the same reason whatever the commit's hash. Its
trailer then also named a reworded citation in a test's comment, two
lines' indentation and a blank line, and Main added:

Weakens-judged: 573a620a2 (Main, 2026-11-27: accepted: docstring splits,
renames, a reworded citation, indentation and a blank line; no assertion
removed or loosened)

The first tests commit's trailer names the deferral test it removes and
the four tests that take their first record from the Go job cap, and
Main judged it:

Weakens-judged: ed79589cb (Main, 2026-11-27: accepted: the deferral test
removed for the join (russ, 2026-11-27, Accept both); four tests take
their first record from the Go job cap, with their assertions kept and
one added)

russ's "Accept both" that this judgment names is recorded in row F1100.

The tests commit for a served mark's window, a holder's end and exit 1
has a trailer that names each test it touches, and Main judged it:

Weakens-judged: 785edb420 (Main, 2026-11-27: accepted: a case and an
assertion added; docstrings split or extended; no assertion removed or
loosened)

The tests commit for a reservation of no pool and a refusal before
admission drops a docstring's clause about a path the code no longer
has, and Main judged its trailer, kept as
`refs/keep/f1100-a3-judged-c21a0449b`:

Weakens-judged: c21a0449b (Main, 2026-11-27: accepted: docstring only,
no assertion removed, one added; no trailer was required)

Main judged the trailer as rewritten, which 785edb420 rebuilt carries as
278ca5fca. They are kept as `refs/keep/f1100-a3-judged-573a620a2`,
`refs/keep/f1100-a3-judged-ed79589cb`,
`refs/keep/f1100-a3-judged-785edb420` and
`refs/keep/f1100-a3-judged-278ca5fca`; each judgment holds for its
reason whatever the commit's hash.

**A started job's end, its one slot, and the one ask.** Each of these
follows the model as it stands, which needs no change ("Model first for
both": Main's, 2026-11-27, row F1100, not russ's words).
`formal/admission_waiting_set.tla:Request` is one transaction: the
check, the join and the decision of the set. Every capacity decision is
AllowedIn's, whose FreeSlot counts Slot, the entries reserved or running
on the pool, so a set reservation not yet started holds its slot
against every request.

- A started run completes, at its every end, each key it started with
  (End). An open one would be failed by release_dead once its holder
  exits, and its charge dropped before a reading covers the spend.
- A job admitted at its join runs with no `--reservation-id`; admission
  takes a reservation's holder, by its pid and start time, as its
  started job, so the job and its reservation hold one slot.
- A plain check fails the reservations of dead holders (Fail), reading
  the holders in `/proc` when it is given no `--running-from-proc`, as a
  session's turn (`tools/agents/foreman_session.py`) and an Agent
  subagent (`tools/agents/agent_guard.py`) give none. It then counts the
  set's slots as a decision does. A session's turn and a deferred
  record's run ask so, outside the set's order, until plan items 4 and
  5 make them entries.
- A run that may wait asks once, by its join, as Request is, so it
  cannot pass an entry waiting on its pools between two calls.
- A cancel judges a served mark at its own time (`--now`, or the
  clock), so a mark past its end answers that the entry is gone even
  before a check or decide drops it.
- The starter's run of an admitted entry (`--reservation-id`) that one
  of foreman's own capacity checks defers wakes no one: its launcher
  heard of the job when it joined the set.

The dashboard's parse of foreman's argv takes `--reservation-id`'s
value. The tests of the first four fail first, at tree fd8586de9cde, in
`captures/f1100_a3_slice3_red.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice3_red.log
AssertionError: Tuples differ: (0, 'admitted: test/m\nreservation: plain\n') != (1, '')
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice3_red.log
AssertionError: '' != 'reserved: next\n'
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice3_red.log
AssertionError: Tuples differ: ('K', '25.33', '/l/lane-2') != ('25.33', '/l/lane-2', 'step-25.33')
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice3_red.log
AssertionError: Lists differ: [['check', '--model', 'opencode-go/claude-[220 chars]-0']] != []
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice3_red.log
AssertionError: Lists differ: [] != [['reservation-complete', '--reservation-id', 'K']]
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice3_red.log
AssertionError: Lists differ: [] != ['K']
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice3_red.log
Executed 3 out of 3 tests: 3 fail locally.
```

With the code, at tree c3aca42489b8, they pass with the model's cells
and the ledger's, deferred launch's, dashboard's and session's tests, in
`captures/f1100_a3_slice3_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice3_green.log
Executed 11 out of 11 tests: 11 tests pass.
```

They are kept as `refs/keep/f1100-a3-cap-6e842e9f6` and
`refs/keep/f1100-a3-cap-5fa1f0554`, the commits they ran at, with the
trees of the branch's tests and code commits. The tests commit's
trailer names each test whose expected calls the one ask and the
completion change. Its first line, that none is removed or loosened, is
wrong: three assertions are removed, `released == [[worker]]`, the
reservation id being neither the worker's nor the review's, and
`admission_calls() == []` for the starter's run. Each pinned the
two-call sequence, a worker check that reserved and then failed, and
each is replaced by one of the new behaviour: `calls == ["check"]`,
`released == []`, and the starter's run completing its reservation.
A fourth change is an expected value: the admission calls of
`test_a_job_of_two_models_joins_once_with_both`, which were
`["check", "check", "reservation-failed", "check"]`, are `["check"]`,
the one ask.
Main judged it, kept as `refs/keep/f1100-a3-judged-b701bb60c`, and
ruled that no reword follows: a false commit message is fixed on top,
and the land's squash message, where one is written, names the replaced
assertions truly, without "none removed or loosened" (Main's,
2026-11-27, row F1100, not russ's words):

Weakens-judged: b701bb60c (Main, 2026-11-27: accepted: the assertions
of the two-call join are replaced by the one-ask ruling's, and the
starter's run now asserts its reservation-complete)

The test of a plain check given no `--running-from-proc` fails first,
at tree 7b1924b8c3b5, in `captures/f1100_a3_slice4_red.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice4_red.log
AssertionError: Tuples differ: (1, '') != (0, 'admitted: test/m\nreservation: plain\n')
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice4_red.log
Executed 1 out of 1 test: 1 fails locally.
```

With the code, at tree b0611dfacc8d, it passes with the rest, in
`captures/f1100_a3_slice4_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice4_green.log
Executed 11 out of 11 tests: 11 tests pass.
```

They are kept as `refs/keep/f1100-a3-cap-68fda9e60` and
`refs/keep/f1100-a3-cap-4d21cb547`, the commits they ran at, with the
trees of the branch's tests and code commits.

The tests of a cancel's mark and of the starter's deferred run fail
first, at tree 9e85689ae5f4, in `captures/f1100_a3_slice5_red.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice5_red.log
AssertionError: 5 != 1 : admission: entry k was served by a decision: its reservation has gone since
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice5_red.log
AssertionError: Lists differ: ['25.96 finished: deferred: Gemini weekly [182 chars].md'] != []
```

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice5_red.log
Executed 2 out of 2 tests: 2 fail locally.
```

With the code, at tree 885cabf7d79f, they pass with the rest, in
`captures/f1100_a3_slice5_green.log`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice5_green.log
Executed 11 out of 11 tests: 11 tests pass.
```

They are kept as `refs/keep/f1100-a3-cap-0e8824872` and
`refs/keep/f1100-a3-cap-7a273cbe2`, the commits they ran at, with the
trees of the branch's tests and code commits.

The tests call one helper for the checks, and comments and the README
name no plan item; no behavior changes, and at tree 9a19532e5d2b everything
above still passes, in `captures/f1100_a3_slice6_green.log`, kept as
`refs/keep/f1100-a3-cap-557563176`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice6_green.log
Executed 11 out of 11 tests: 11 tests pass.
```

The docstring and README name the no-answer verdict and how each kind
of run asks admission, and row F1100 records russ's "Accept both",
Main's "Model first for both" and Main's ruling that a false commit
message is fixed on top, all of 2026-11-27 (the Weakens-judged
judgments above are recorded here, not in the row); no behavior
changes, and at tree 67aedfaa66f0 everything above
passes with the repository's shape and style checks, in
`captures/f1100_a3_slice7_green.log`, kept as
`refs/keep/f1100-a3-cap-8edbfebca`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice7_green.log
Executed 13 out of 13 tests: 13 tests pass.
```

Row F1100 records every ruling this note cites as the row's, the
README says that a `--no-defer` run is refused (exit 2) where a run
that may wait joins the set, and that a run the starter started asks
nothing; no behavior changes, and at tree 4eb4a5cd44cd everything above
passes with the repository's shape and style checks, in
`captures/f1100_a3_slice8_green.log`, kept as
`refs/keep/f1100-a3-cap-e2a62a47f`:

```capture=docs/plan/notes/f1100-waiting-set/captures/f1100_a3_slice8_green.log
Executed 13 out of 13 tests: 13 tests pass.
```

**The starter's Weakens judgment.** The starter's tests commit has one
`Weakens:` reason, for the test that the starter waits for the foreman
it starts. It is not a dcfs test, so Main judged it:

Weakens-judged: 9449ed499 (Main, 2026-11-27: accepted: the sleep becomes
a FIFO the test releases; the marker assertion is kept, and a
reaped-child assertion is added)

The judgment holds for that reason whatever the commit's hash. The
commit Main judged is kept as `refs/keep/f1100-b-judged-9449ed499`; the
branch's commit has its tree and its `Weakens:` reason, on A3's later
tip.

The dashboard reader's tests commit, d189d717f, has one too, which
Main judged:

Weakens-judged: d189d717f (Main, 2026-11-28: accepted: hand-written
partial ledgers written whole; the partial forms now assert no answer, a
stricter expectation from one reader)

**Which events run Decide:**

- the refresh unit's meter reading, which releases the charges whose
  lag has passed: from plan item 3,
  `tools/agents/dashboard_lanes.py:sweep_deferred`, the refresh unit's
  ExecStartPost, makes one call per reading, of the starter
  (`deferred_launch.py sweep`: Decide, the start of what it reserved,
  and the retry of any deferred records), whether or not a record is
  there, so a waiting entry never depends on a record to be admitted;
- a run's end, which row F1029 is adding to the sweep;
- a refusal: the request itself, in its own transaction;
- a cancel, and a failed start;
- a recorded reset token (`tools/agents/dashboard_lanes.py:meter_reset`,
  F1057), which zeroes the pool's meter mid-window, so every entry on
  the pool, hopeless or not, is judged again;
- a message that joins a waiting turn, which changes the items the entry
  serves and so its rank (from plan item 4, when turns are entries);
- a change of the order: an outage opened or closed, or a re-rank
  (`SetOrder`, `ReRank`, `Close`), which passes no admission;
- a review round recorded for a step (`ReachReview`), which exempts the
  step's later runs from the pace line.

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
reads its preferred work from the set rather than from two sources. The
launches move to the set in plan item 3 (`blocked_launches` reads the
set's launches, and the records until plan item 5 removes them), and the
turns in plan item 4 (`queued_turns` reads the set's turns).

## The plan

One land each, model first:

1. This model and this note (F1100).
2. Test first, the set in the reservation ledger and Decide in
   `tools/agents/admission.py`.
3. `tools/agents/deferred_launch.py` reduced to the starter and its
   views; the deferred records stay for foreman.py's own capacity
   refusals and for the screens that
   `tools/agents/screen_driver.py:chain_launcher` defers (held, or
   behind a deferred launch).
   `tools/agents/dashboard_lanes.py:sweep_deferred` makes one call per
   meter reading, of the starter (`deferred_launch.py sweep`), with or
   without records; the starter also retries the records while any
   remain. `tools/agents/dashboard_lanes.py:sweep_deferred_launches`,
   which ran the sweep only when a record was there, is dropped. `list`,
   `cancel`, `idle_pools`, planning's `blocked_launches`, the chain
   funding's demand (`tools/agents/admission.py:_chain_demand`) and a
   screen's wait behind launches (`tools/agents/screen_driver.py`) read
   the set's launches, and the records while any remain. Row F1226,
   test first: foreman.py fails every reservation it holds when it
   refuses after admission's call (a model with no live charge holds
   none).
4. The drainer's turns and the screens moved into the set: the starter
   starts them; `chain_launcher` writes no record (a held screen is an
   entry with its `not_before`), so from here the records the readers
   of plan item 3 read are foreman.py's capacity refusals' only; the
   walk's order puts a screen behind the set's launches, and its wait
   counts the records only; `STATE.deferred` and `sweep_deferred`'s
   wake-up of deferred coordinators go; queued free-pool work is an
   entry; and planning's `queued_turns` reads the set's turns.
5. After row F1217 (foreman.py's capacity checks as admission's pools):
   the deferred records removed, with the starter's retry of them (the
   held-launch sweep, with its one start per bucket, `CLAIM_SECONDS`,
   `tried_at`, `tried_state` and the rotation, which plan item 3 folded
   into `deferred_launch.py sweep`), the views', planning's and the
   chain funding's reading of the records, and a screen's wait behind
   them. No deferred record is left,
   and no held launch is retried on the refresh unit. The rest stays: the
   refresh unit and its timer, which is the meter reading's;
   `tools/agents/dashboard_lanes.py:sweep_deferred` as its
   ExecStartPost, whose one call of the starter runs Decide after each
   reading; and
   `tools/agents/dashboard_lanes.py:sweep_main_inbox`, F972's retry of
   Main's inbox, which this plan does not touch (row F1219 asks delivery
   whether that retry should ride the timer).
