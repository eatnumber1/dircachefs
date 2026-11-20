# F1030: quota-control duties pass the burn controls they control

russ, 2026-11-17 (`docs/plan/followups/F1030.tsv`): "yes to exempting
agents controlling quota from being gated by pools they control. We need
to be careful to avoid timers here though or it'll burn through quota."

The evidence is two starvations of one shape. On 2026-11-13 admission
refused Erlang, the owner of its own starvation fix, and Main moved Erlang
to class 1 by hand (F888). On 2026-11-16/17 pacing on the Claude Max week
held Lamport, who balances the load, for about 21 hours while Max ran over
its line and the free pools sat idle (F1029, which runs as an outage under
F998). This note is the design, model first; no production code is in
this change.

## The intent

A turn whose job is to control quota must not be refused by the controls
it exists to tune: otherwise the controls lock out their own repair. The
cost that matters is quota: an exemption that can recur on its own spends
without limit. So the exemption is tied to events, each consumed once,
and nothing that happens by the clock can create one.

## The design

1. **The duties are named in one tracked table**, not in class lists:
   `tools/agents/config/quota_duties.toml` (proposed), read by an existing
   module (`tools/agents/admission_policy.py`; no new Python file:
   `docs/rules/style/freeze-python.md`). One entry per duty:

   ```toml
   [[duty]]
   name = "load-balancing"
   owner = "Lamport"            # an efforts roster name
   # controls: "*" or a list of pool names (tools/agents/config/pools.toml)
   controls = "*"
   events = ["message", "idle", "crossing"]

   [[duty]]
   name = "quota-planning-and-admission"
   owner = "Erlang"
   controls = "*"
   events = ["message", "crossing"]

   [[duty]]
   name = "meter:<pool>"         # one per pool meter
   owner = "<to be named by Main>"
   controls = ["<pool>"]
   events = ["message", "crossing"]
   ```

   A table that cannot be read, or an entry that does not parse, names no
   duty: no answer is no exemption, as
   `tools/agents/admission.py:row_is_open_outage` and
   `tools/agents/admission.py:pacing_on` already read it. The owners of
   load balancing and of admission are F1029's and F1030's own words; the
   owners of the pool meters are an open question below.

2. **A turn of a duty passes the burn controls of the pools the duty
   controls, and only those**: pacing
   (`tools/agents/admission.py:pace_refusal`), the reserve-ramped
   ceiling (`tools/agents/admission.py:pool_target`, which
   `tools/agents/admission.py:budget_refusal` and
   `tools/agents/admission.py:_headroom_decision` apply), displacement
   by planned work (`tools/agents/admission.py:priority_refusal`,
   through `tools/agents/admission_policy.py:scarcity_refusal`) and the
   chain holds (`tools/agents/admission.py:_chain_holds`). On a pool the
   turn draws but the duty does not control, every control applies.
   Still refusing, everywhere: the concurrency limit
   (`tools/agents/admission.py:concurrency_refusal`), the screen rule
   (`tools/agents/admission.py:screen_refusal`), the exempt ceiling,
   the larger of the pool's own limit (100% of its meter) and
   `tools/agents/admission.py:pool_target`, the other jobs'
   reservations (`tools/agents/admission.py:reserved_decision`), marks,
   the API ledger and freshness. An exemption only removes refusals; its ceiling
   is the pool's own limit, never one below the ceiling the pool would
   apply without it.

3. **Only an event justifies an exemption.** Three kinds:
   - a message to the duty's owner, from outside the exempt turns: from
     Main, from russ, or from a turn that paid the burn controls;
   - the idle-pool event, which the deferred sweep already tells once per
     record and episode (`tools/agents/deferred_launch.py:idle_pools`,
     its memory `tools/agents/deferred_launch.py:IDLE_TOLD`);
   - a meter crossing a line (a pace line, a ceiling, a reserve), once per
     pool, line and window. No producer exists yet: the dashboard's
     meter reading, the one approved timer
     (`docs/rules/process/agent-timers.md`), would compare each reading
     with the last and tell the duties that control the pool. The event's
     identity is (pool, line, window reset), so a meter that dips and
     rises again inside a window does not make a second one.

   A message an exempt turn sends wakes its addressee but exempts
   nothing (the model's `chain` bug shows why: exempt turns would fund
   each other). A timer (a cron row, an agent's own wake, a periodic
   sweep) makes no event. `tools/agents/cron_install.py` already refuses
   a cron row that wakes a coordinator
   (`tools/agents/cron_install.py:COORDINATOR_WAKERS`,
   `tools/agents/cron_install.py:COORDINATOR_WAKER_SUBCOMMANDS`).

4. **An event is consumed once, by the admission that cites it.** A
   claim names the duty, the controls it may pass and the event's id: a
   message's inbox name (`tools/agents/foreman_session.py:queue`), an
   idle episode's (record, pool, episode), a crossing's (pool, line,
   reset). Admission records the id as consumed in the reservation
   ledger, under the same flock and in the same transaction as the
   reservation (`tools/agents/admission.py:_check` holds
   `tools/agents/admission_reservations.py:transaction` for
   `tools/agents/admission.py:reserved_decision`). A cited id already
   consumed exempts nothing. A refusal consumes nothing, so the deferred
   turn's next try (a new message, or the sweep's retry,
   `tools/agents/dashboard_lanes.py:sweep_deferred`) is still exempt:
   the sweep is a timer, but it only retries; it cannot add an exempt
   turn, because the turn it retries cites the same event. A turn reads
   its whole inbox (`tools/agents/foreman_session.py:batch`), so it
   consumes every event waiting for it.

5. **A claim does not travel.** A turn's runs inherit its claims through
   `DCFS_WORK_CLAIMS` (`tools/agents/foreman_session.py:run_batch`;
   `tools/agents/foreman.py` passes them to admission with
   `--work-claims`; `tools/agents/deferred_launch.py:LAUNCHER_ENV` keeps
   them for a deferred launch), and the messages the turn queues inherit
   them too (`tools/agents/foreman_session.py:main` reads
   `DCFS_WORK_CLAIMS` for `queue`). The priority keeps travelling; the
   exemption fields (duty, outage, event) are dropped on inheritance. A
   run of the turn cites an event the turn consumed, so it would pass
   nothing anyway; the drop keeps the claim honest.

### The bound

Exempt admissions are at most the events from outside the exempt turns,
and each costs at most a turn's measured maximum on each pool the duty
controls. So in a window the exempt spend on a pool is at most

```text
(messages to the duty owners from Main, russ and paid turns
 + idle episodes told to them
 + lines crossed on the pools they control)
x the largest measured turn cost on the pool.
```

Timers add nothing to this sum, and exempt turns add nothing to it, so a
duty with nothing happening around it spends nothing exempt. The model
checks the first factor
(`formal/admission_quota_duty.tla:ExemptSpendBounded`: exempt admissions
at most the events from outside); the second is the existing measured
maximum (`tools/agents/admission_reservations.py:measured_maximum`), which
is what the reservation already charges.

## The model

Two modules. `formal/admission_quota_duty.tla`, below, checks where an
exemption comes from: events, consumed once, no timers. The burn
controls as one predicate, with the guarantees admission gives its
consumers, are `formal/admission_combined.tla` (Main 596, the section
after this one).

`formal/admission_quota_duty.tla`: one duty, whose turns draw pools `pa`
and `pb` and which controls `pa`; `pb` is drawn by no chain, so the
screen rule holds it to one job. The burn controls are one environment
bit per pool that may refuse at any moment (an over-approximation of
controls that move with time, demand and the meters). The environment
produces events (a message, an idle episode, a crossing); a timer wakes
the duty with no event; the duty's turn may send a message (an event from
an exempt turn when it is exempt) and start a run that inherits its
claim; other work pays every control. Every job costs one unit on each
pool it draws.

| Property | Says |
|---|---|
| `NoTimerExemption` | no job is exempt without an event to cite; the only such job is a timer's turn |
| `ExemptTracesToEvent` | every event an exemption cites is consumed by it, and cited once |
| `ExemptOnlyControlled` | an exemption passes only the burn controls of pools the duty controls |
| `DutyNotStarved` | a turn with an event, let through by concurrency, the screen rule, the pool's limit and the controls of pools the duty does not control, is not refused by the controls of the pools it controls |
| `ConcurrencySafe`, `ScreenSafe`, `QuotaSafe` | the physical limits still hold |
| `ExemptSpendBounded` | exempt admissions are at most the events from outside |
| `EventServed` | (duty controls every pool it draws) an event from outside is consumed unless a pool is at its limit |

The cells: `formal/MC_admission_quota_duty.cfg` (the duty controls `pa` only)
and `formal/MC_admission_quota_duty_all.cfg` (it controls both, and
`EventServed` is checked under fairness of the duty's admission and of
every job's end, with no fairness for the burn controls or the events).
Each known bug puts one mistake back
(`formal/known_bugs/admission_quota_duty_*.cfg`):

| Variant | The mistake | Breaks |
|---|---|---|
| `before` | no exemption: admission as it is (F888, F1029) | `DutyNotStarved` |
| `before_all` | the same, in the `_all` cell, checked against `EventServed` alone | `EventServed` |
| `timer` | a timer's wake exempts | `NoTimerExemption` |
| `twice` | admission consumes no event (F998's claim, good while its row is open) | `ExemptTracesToEvent` |
| `twice_spend` | the same, checked against the bound alone | `ExemptSpendBounded` |
| `leak` | the exemption covers a pool the duty does not control | `ExemptOnlyControlled` |
| `chain` | a message from an exempt turn exempts its addressee | `ExemptSpendBounded` |
| `unlimited` | the exemption passes the concurrency limit | `ConcurrencySafe` |
| `unscreened` | the exemption passes the screen rule | `ScreenSafe` |

`QuotaSafe` has no variant of its own: an exemption never touches the
pool's own limit in the model, and the `unlimited` variant shows the
shape of that mistake. Bounds: two pools, two events, one timer wake,
one run, two other jobs (one in the `_all` cells, which keeps the
liveness check small), a limit of two jobs and three units per pool. The
burn controls are an environment bit, so the model says nothing about
how pacing or displacement compute their answer; that is
`formal/admission_quota_planning.tla`'s and the reference models'
subject.

The run: this model's two cells and nine known bugs, with the combined
model's nineteen targets (the next section), in one uncached run, all
passing (each known bug and witness passes by finding its violation).
With the lanes' quiet Bazel settings the run prints only its summary, so
each test's log is captured beside it from `bazel-testlogs`. The
header's date is the command's start; the run waited in
`tools/agents/bazel_gate.py`'s queue behind other lanes' work, so the
test logs carry later times.

```capture=docs/plan/notes/f1030-quota-duty/captures/bazel-run.log
Executed 30 out of 30 tests: 30 tests pass.
```

The design cell (the duty controls `pa` only) and the `_all` cell (it
controls both; `EventServed` checked):

```capture=docs/plan/notes/f1030-quota-duty/captures/admission_quota_duty_test.log
47066 states generated, 11444 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 17.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 7 and the 95th percentile is 3).
Finished in 04s at (2026-11-18 16:45:05)
tlc_test: TLC exited with status 0
tlc_test: PASS: no error found
```

```capture=docs/plan/notes/f1030-quota-duty/captures/admission_quota_duty_all_test.log
46211 states generated, 11500 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 17.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 7 and the 95th percentile is 3).
Finished in 06s at (2026-11-18 16:45:12)
tlc_test: TLC exited with status 0
tlc_test: PASS: no error found
```

Admission as it is today starves the duty (the failing-first cell for
F1030): an event, then pacing on `pa`.

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_quota_duty_before_test.log
tlc_test: PASS: found the expected violation: Invariant DutyNotStarved is violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_quota_duty_before_all_test.log
tlc_test: PASS: found the expected violation: Temporal properties were violated
```

A timer's wake, then an exempt admission:

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_quota_duty_timer_test.log
tlc_test: PASS: found the expected violation: Invariant NoTimerExemption is violated
```

An event, then an admission that leaves it pending; and, against the
bound alone, a second exempt turn on the same event:

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_quota_duty_twice_test.log
tlc_test: PASS: found the expected violation: Invariant ExemptTracesToEvent is violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_quota_duty_twice_spend_test.log
tlc_test: PASS: found the expected violation: Invariant ExemptSpendBounded is violated
```

An event, pacing on `pb`, an admission that passes it:

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_quota_duty_leak_test.log
tlc_test: PASS: found the expected violation: Invariant ExemptOnlyControlled is violated
```

An event, an exempt turn that sends a message and ends, and a second
exempt turn on that message:

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_quota_duty_chain_test.log
tlc_test: PASS: found the expected violation: Invariant ExemptSpendBounded is violated
```

Two other jobs fill `pa`, or one holds `pb`, and the exempt turn starts:

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_quota_duty_unlimited_test.log
tlc_test: PASS: found the expected violation: Invariant ConcurrencySafe is violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_quota_duty_unscreened_test.log
tlc_test: PASS: found the expected violation: Invariant ScreenSafe is violated
```

Why a new module and not an extension of
`formal/admission_quota_planning.tla`: that model has one pool, one
preferred job and time as sweeps; this one needs several pools (control
versus draw), events with identities and a duty's turns. Sharing would
add every variable of each to the other's state space and checks.

## Main 596: the burn controls as one predicate

Main 596 asked for the shape the formal-model composition sweep (F1033,
`docs/plan/notes/formal-composition-sweep-2026-11-17.md` on its branch,
section "2.1 Admission's refusal terms, over coordinator turns") proposes:
one small module on `formal/admission_reservation_release.tla` that writes
production's refusal predicate once, checks that a fitting quota-control
turn is admitted and that an exemption is monotone, states admission's
guarantee to its consumers, and states what the outage path's dropped
holds weaken. That module is `formal/admission_combined.tla`.

### Why a module on the release model, and the duty model kept

The sweep's shape, not an extension of `formal/admission_quota_duty.tla`. The
two models answer different questions, and each answer holds for the
other's environment:

- `formal/admission_quota_duty.tla` is about claims and events: where an
  exemption comes from, that each event is consumed once, that no timer
  and no exempt turn makes one, which pools it covers. Its burn controls
  are one free environment bit per pool, so its safety properties hold
  for every way the controls can answer, the combined predicate
  included; and `EventServed` assumes no fairness of them. Nothing it
  proves depends on how pacing or the ceiling compute.
- `formal/admission_combined.tla` is about the predicate: given a turn
  and its claim, which terms refuse it. It reuses the release model's
  meter, held charges, lag and release unchanged (it extends
  `formal/admission_reservation_release.tla`) and adds time (the
  reserve, the ramp and the pace line), the chain holds and planning's
  preferred work as environment amounts, concurrency and the screen
  rule, and one claim per turn, consumed by the turn's admission. Where
  an exempting claim comes from it leaves to the duty model.

Extending the duty model instead would multiply its 11,444 states by a
meter, the held charges and time, and still leave the release model's
`FitTurnAdmitted` (the liveness property the consumers lean on) in
another module. On the release model, `FitTurnAdmitted` is checked with
every term present by naming it in a cell. The release model's own
`Ceiling` is set above every path's (an `ASSUME`; 8 in the cells, over a
limit of 6), so its `Reserve` guard never decides and each path's own
ceiling is what a property checks (Hamming's f1030x round 1: with
`Ceiling` equal to the exempt ceiling, a variant without that ceiling
passed). The base's `CeilingSafe` cannot fail in these cells, since the
spend is at most 4, so it is not listed: `ExemptWithinLimit` and
`OrdinaryUnderTargetAndPace` check the ceilings.

### What the combined model checks

One pool, the Claude week, whose limit is `Cap` (100%), and two
coordinators with two turns each, an envelope of 2 and a spend of 1 (the
release model's cell). Every turn carries one claim (Main 589's one
claim model): `none`; `duty`, for the duty's owner `c1`; `outage`, while
the row is open. The fourth kind, `deciding`, passes pacing only; no
turn carries it, to keep each cell under the small class's 100,000
states (`third_party/tlaplus/tlc.bzl:TLC_CLASSES`), and `ExemptMonotone`
checks its path as a predicate in every state. The ordinary path is
`tools/agents/admission.py:admit` and
`tools/agents/admission.py:_headroom_decision` in order:
`tools/agents/admission.py:concurrency_refusal`,
`tools/agents/admission.py:screen_refusal`,
`tools/agents/admission.py:budget_refusal` against
`tools/agents/admission.py:pool_target`,
`tools/agents/admission.py:pace_refusal` against
`tools/agents/admission.py:pace_line`,
`tools/agents/admission.py:priority_refusal`
(`tools/agents/admission_policy.py:scarcity_refusal`, one preferred item
that is committed when it fits the room) and the chain holds of
`tools/agents/admission.py:_chain_holds`. The exempt path (duty and
outage, as the design makes them one) keeps concurrency, the screen rule
and the meter plus the other turns' held charges, under
`Max(Cap, PoolTarget)`: the pool's own limit, never below its target.

| Property | Says |
|---|---|
| `DutyAdmitted` | a duty's waiting turn with an event that fits the physical meter (a slot, no screen in the way, meter plus held charges plus its envelope under the limit) is not refused |
| `ExemptMonotone` | in every reachable state, if the ordinary path (claim `none` or `deciding`) admits, the exempt path admits |
| `ExemptCeilingNotBelowTarget` | the exempt ceiling is never below `tools/agents/admission.py:pool_target`; true by the design's definition (`Max(Cap, PoolTarget)`), so it informs only because `outage100` breaks it |
| `ExemptWithinLimit` | an admission enabled for an exempt claim stays under `Max(Cap, PoolTarget)`: the pool's own limit, or its target where that is higher |
| `OrdinaryUnderTargetAndPace` | an admission enabled for an ordinary claim stays under `tools/agents/admission.py:pool_target` and, where pacing applies to its claim, under the pace line |
| `DecidingLiftsPacingOnly` | wherever the ordinary path would admit a deciding claim, the target, the chain holds and the committed preferred work are met |
| `OutageOnlyForItsRow` | an outage claim is carried only by a turn launched for its row (F1001; Main 629) |
| `HeldRoomTakenOnlyByExempt` | no admission enabled for an ordinary claim takes room that a chain hold or planning's committed preferred work keeps (stated over the enabled admissions, since `Admit`'s guard is a state predicate) |
| `DutyEventuallyAdmitted` | a duty's waiting turn with an event is admitted, or the spend so far leaves no room for its envelope under the limit |
| `ConcurrencySafe`, `ScreenSafe` | the physical limits still hold |

The fairness is the release model's over the whole predicate: time
passes, readings come, turns end and age, and a turn whose admission is
enabled infinitely often is admitted
(`tools/agents/dashboard_lanes.py:sweep_deferred` retries every deferred
coordinator after every reading). There is no
fairness for the chain holds, the preferred work or new turns, so a hold
may stay for ever.

The cells: `formal/MC_admission_combined.cfg` (a target of 5 under a limit of
6, a reserve gone at the ramp, pacing on, one slot),
`formal/MC_admission_combined_over.cfg` (a target of 7 over the limit of 6, as
Main's 115 for the Claude week: 7/6 is about 117%, the nearest these
integers come; two slots) and
`formal/MC_admission_combined_screen.cfg` (a pool no chain draws: the screen
rule, no pacing). Each known bug puts one mistake back
(`formal/known_bugs/admission_combined_*.cfg`):

| Variant | The mistake | Breaks |
|---|---|---|
| `before` | no duty exemption: admission as it is | `DutyAdmitted` |
| `before_live` | the same, against the guarantee alone | `DutyEventuallyAdmitted` |
| `outage100` | the exempt ceiling is `tools/agents/admission.py:OUTAGE_CEILING` (100), under a target of 115 | `ExemptMonotone` |
| `outage100_target` | the same, against the ceiling alone | `ExemptCeilingNotBelowTarget` |
| `unheld` | the ordinary path skips the chain holds | `HeldRoomTakenOnlyByExempt` |
| `unlimited` | the exemption passes concurrency | `ConcurrencySafe` |
| `unscreened` | the exemption passes the screen rule | `ScreenSafe` |
| `nolimit` | the exempt path drops its own ceiling | `ExemptWithinLimit` |
| `unpaced` | the ordinary path skips `tools/agents/admission.py:pace_refusal` | `OrdinaryUnderTargetAndPace` |
| `deciding_unheld` | a deciding claim skips the holds too | `DecidingLiftsPacingOnly` |
| `unplanned` | the ordinary path skips `tools/agents/admission_policy.py:scarcity_refusal` | `HeldRoomTakenOnlyByExempt` |
| `outage_leak` | an outage claim reaches a turn not launched for its row | `OutageOnlyForItsRow` |

Four witness cells (`MC_admission_combined_witness_*.cfg`) run the design
against a property it does not have, and pass by finding the
counterexample:

| Witness | Property it breaks | Shows |
|---|---|---|
| `ordinary` | the base's `FitTurnAdmitted`, for every turn | admission gives an ordinary turn no eventual admission |
| `one_reading` | `OneReadingSuffices` | one reading after a refusal does not admit, even a duty's turn |
| `held` | `HeldRoomNeverTaken` | an exempt turn takes room the holds keep |
| `double` | `HoldsNeverDoubleBooked` | an ordinary turn takes room the two holds keep together |

Bounds: one pool, two coordinators, two turns each, three ticks, holds of
0 or 2; each cell has 32,172 to 38,892 distinct states (below). The time
is three readings of one window, so the model has no reset; a hold that
outlasts the window is a hold for ever here, as in the release model.

The run is the one above (the duty model's section). The three cells:

```capture=docs/plan/notes/f1030-quota-duty/captures/admission_combined_test.log
239661 states generated, 32172 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 23.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 8 and the 95th percentile is 3).
Finished in 18s at (2026-11-18 16:45:40)
tlc_test: TLC exited with status 0
tlc_test: PASS: no error found
```

```capture=docs/plan/notes/f1030-quota-duty/captures/admission_combined_over_test.log
300217 states generated, 38892 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 23.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 8 and the 95th percentile is 3).
Finished in 24s at (2026-11-18 16:46:13)
tlc_test: TLC exited with status 0
tlc_test: PASS: no error found
```

```capture=docs/plan/notes/f1030-quota-duty/captures/admission_combined_screen_test.log
234931 states generated, 32172 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 23.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 8 and the 95th percentile is 3).
Finished in 16s at (2026-11-18 16:45:41)
tlc_test: TLC exited with status 0
tlc_test: PASS: no error found
```

The known bugs, each finding its violation: the pace line at the
window's start refuses a duty's turn (`before`); a chain hold that stays
starves it (`before_live`); with a target of 7 over the limit of 6, two
held charges and a meter of 1 leave 7, which a deciding turn may reach
and the outage ceiling refuses (`outage100`), and that ceiling is below
the target from the first state (`outage100_target`); an ordinary turn
admitted into a chain hold (`unheld`); an exempt turn beside a running
one with one slot (`unlimited`) or on an unchained pool (`unscreened`).
Hamming's f1030x round 1 added five: an exempt turn over the pool's
limit under the base's higher `Ceiling` (`nolimit`); an ordinary turn
over the pace line at the window's start (`unpaced`); a deciding claim
admitted into a chain hold (`deciding_unheld`); an ordinary turn
admitted into the room committed preferred work keeps (`unplanned`); an
outage claim on a turn not launched for its row (`outage_leak`).

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_combined_before_test.log
tlc_test: PASS: found the expected violation: Invariant DutyAdmitted is violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_combined_before_live_test.log
tlc_test: PASS: found the expected violation: Temporal properties were violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_combined_outage100_test.log
tlc_test: PASS: found the expected violation: Invariant ExemptMonotone is violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_combined_outage100_target_test.log
tlc_test: PASS: found the expected violation: Invariant ExemptCeilingNotBelowTarget is violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_combined_unheld_test.log
tlc_test: PASS: found the expected violation: Invariant HeldRoomTakenOnlyByExempt is violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_combined_unlimited_test.log
tlc_test: PASS: found the expected violation: Invariant ConcurrencySafe is violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_combined_unscreened_test.log
tlc_test: PASS: found the expected violation: Invariant ScreenSafe is violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_combined_nolimit_test.log
tlc_test: PASS: found the expected violation: Invariant ExemptWithinLimit is violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_combined_unpaced_test.log
tlc_test: PASS: found the expected violation: Invariant OrdinaryUnderTargetAndPace is violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_combined_deciding_unheld_test.log
tlc_test: PASS: found the expected violation: Invariant DecidingLiftsPacingOnly is violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_combined_unplanned_test.log
tlc_test: PASS: found the expected violation: Invariant HeldRoomTakenOnlyByExempt is violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/known_bug_admission_combined_outage_leak_test.log
tlc_test: PASS: found the expected violation: Invariant OutageOnlyForItsRow is violated
```

The witnesses. `ordinary`: at the ramp (target 5), with a meter of 2 and
a chain hold of 2 that stays, a turn whose spend fits (2 + 2 <= 6) is
refused for ever. `one_reading`: a reading comes while the other
coordinator's turn still runs, so it releases nothing; the duty's turn,
with a meter of 1 and two held charges (1 + 4 + 2 > 6), is refused,
though the spend leaves room (2 + 2 <= 6). `held`: an exempt turn
admitted beside a chain hold. `double`: at the second tick, with a chain
hold of 2 and preferred work of 2, an ordinary turn fits each (0 + 2 + 2
<= 5) and not both (6 > 5).

```capture=docs/plan/notes/f1030-quota-duty/captures/admission_combined_witness_ordinary_test.log
tlc_test: PASS: found the expected violation: Temporal properties were violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/admission_combined_witness_one_reading_test.log
tlc_test: PASS: found the expected violation: Invariant OneReadingSuffices is violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/admission_combined_witness_held_test.log
tlc_test: PASS: found the expected violation: Invariant HeldRoomNeverTaken is violated
```

```capture=docs/plan/notes/f1030-quota-duty/captures/admission_combined_witness_double_test.log
tlc_test: PASS: found the expected violation: Invariant HoldsNeverDoubleBooked is violated
```

### (1) Composed: a fitting duty turn, and monotone exemptions

`DutyAdmitted` and `DutyEventuallyAdmitted` hold in all three cells;
admission as it is breaks both (`before`: the pace line at the window's
start refuses the duty's turn; `before_live`: a chain hold that stays
refuses it for ever). `ExemptMonotone` and `ExemptCeilingNotBelowTarget`
hold for the design and break for today's outage path under a target
above the limit (`outage100`): with the Claude week's target at 115, an
outage turn is refused where an ordinary turn of the same state would be
admitted. That is the 100%-ceiling refusal of the incident in F1033's
note, and why the design's ceiling is `Max(Cap, PoolTarget)`
(`tools/agents/admission.py:pool_target`), not
`tools/agents/admission.py:OUTAGE_CEILING`.

### (2) The contract with admission's consumers

What admission guarantees, checked (`DutyEventuallyAdmitted`): a duty's
turn with an unconsumed event is eventually admitted, unless the spend
so far leaves no room for its envelope under the pool's limit; under
fairness of time, readings, the end and aging of turns and the sweep's
retries, and with no assumption about pacing, the ramp, planned work or
the chain holds. Nothing else: the ordinary path's `FitTurnAdmitted`
fails (`witness_ordinary`,
`formal/MC_admission_combined_witness_ordinary.cfg`), since a chain
hold or a target under the limit can refuse a turn that fits the spend
for the rest of the window; and a reading that releases no charge (no
completed turn's lag has passed) leaves even a duty's turn refused
(`witness_one_reading`,
`formal/MC_admission_combined_witness_one_reading.cfg`).

So the consumers' assumptions are, in turn:

- `formal/foreman_inbox.tla:MaxDefers` = 1 ("admission admits once a
  reading has changed what it sees") is unsound for every coordinator:
  `witness_one_reading` is a second refusal after a reading, for a duty.
  The sound premise is the checked one: an unbounded `Defer`, with the
  retry after a reading under strong fairness, conditional on the
  coordinator being a duty with an event; for any other coordinator the
  inbox's `DeferredIsWoken` and `EveryMessageRead` hold only after the
  window's reset, which neither model has.
- `formal/foreman.tla:FairSpec`'s weak fairness on the disjunction
  of `Admit(r)`, `Refuse(r)` and `\E by \in Foremen : Start(r, by)`
  says a held run is eventually started or refused; `Start` has no
  quota guard, and a held run is a worker, which no exemption covers
  (open question 2 below), so that fairness is an assumption admission
  does not give inside a window
  (`witness_ordinary`). `QuotaEventuallyResumes` is about a provider's
  reset, not admission, and is not touched.
- `tools/agents/liveness_scan.py:evaluate` skips the "unread, no drainer"
  finding for any deferred coordinator. With the guarantee above, a
  deferred duty is admitted eventually, but a deferred ordinary
  coordinator can wait to the reset, unreported (Lamport's 21 hours).
  Finding for Erlang to file, not fixed here: a deferral that outlasts a
  counted number of readings (not a timer) is a finding, with the
  refusal's reason.

Changing `formal/foreman_inbox.tla` and `formal/foreman.tla` to the
stated premise is their stewards' work (F1033's note,
`docs/plan/notes/formal-composition-sweep-2026-11-17.md`, section
"Admission's guarantee to its consumers (assume-guarantee)", names the
owners); this model is where the premise is checked.

### (3) What the outage path's dropped holds weaken

The outage path drops the chain holds and displacement
(`tools/agents/admission.py:_headroom_decision` empties `held`, and
`tools/agents/admission.py:admit`'s outage branch skips
`tools/agents/admission.py:priority_refusal`), and the design keeps that
for every exempt claim. `HeldRoomTakenOnlyByExempt` holds: an ordinary
turn never takes held room alone. `witness_held`
(`formal/MC_admission_combined_witness_held.cfg`) shows an exempt turn
does. So these guarantees hold except against exempt work:

- `formal/admission_chain_reference.tla:ChainConservation` and
  `ReservationsFit`: a chain's reachable dependent jobs are funded;
- `formal/admission_quota_planning.tla:PreferredFunded`: blocked
  preferred work whose block ends in time still fits.

The bound on the weakening is the exempt spend: under the design, at
most one envelope per event from outside the exempt turns
(`formal/admission_quota_duty.tla:ExemptSpendBounded`); under F998's
outage claim as it is, unbounded while the row is open (that model's
`twice` variant).

`witness_double` (`formal/MC_admission_combined_witness_double.cfg`) is
a finding of the combination, not of F1030: the ordinary path fits the
chain holds (`tools/agents/admission.py:_headroom_decision`) and the
preferred work (`tools/agents/admission_policy.py:scarcity_refusal`,
whose room is the ceiling less the meter and the held charges) each
alone, never together, so an ordinary turn can be admitted into room the
two keep between them. Whether that is a bug depends on whether the
queued preferred work and a chain's dependent jobs can be the same jobs
(then it is double counting, and harmless); I did not check. Finding for
Erlang to file.

## Main 589: one claim model for the four ways past the burn controls

Today four ad-hoc ways let work past the burn controls:

- **The outage claim** (F998): a claim with `outage`
  (`tools/agents/admission_policy.py:claims`) makes
  `tools/agents/admission.py:outage_row` mark the job an outage's; the
  outage branches of `tools/agents/admission.py:admit` and
  `tools/agents/admission.py:_headroom_decision` then drop pacing,
  displacement and the chain holds and use the fixed
  `tools/agents/admission.py:OUTAGE_CEILING` of 100. The claim is good
  while the row is open, on every pool, for every turn and run that
  carries it, and it travels:
  `tools/agents/foreman_session.py:turn_claims` takes it from any
  message, not only a deciding one, and every run the turn starts
  (`tools/agents/foreman_session.py:run_batch`) and every message it
  queues (`tools/agents/foreman_session.py:main`) inherits it. Its spend
  is bounded only by the row's closing.
- **`--deciding`** (`tools/agents/foreman_session.py:admission_refusal`,
  `tools/agents/tell.py:main`): a deciding turn of class 1 or of no class
  skips pacing (`tools/agents/admission.py:pace_refusal`), not the
  ceiling. It also lifts a provider's `@non-deciding` mark
  (`tools/agents/admission.py:mark_refusal`), which is not a burn control.
- **Hand moves between classes** (F888): the class orders the sweep, is
  a fallback priority in the displacement witness, and gates the
  deciding pace skip. Erlang is back in class 3 now
  (`tools/agents/config/priority_classes.toml:class3`).
- **The duty exemption** (this row).

**They are one model.** Work carries a claim; the claim names the
controls it may pass (pace, ramp ceiling, displacement, chain holds),
the pools it may pass them on, and the event that justifies it, which
admission consumes once; its ceiling is the larger of the pool's own
limit and `tools/agents/admission.py:pool_target`, never below the
target. A duty claim covers the pools its duty controls; an outage claim
covers every pool, for the turns launched for its row (F1001); a
deciding claim covers pacing only. The model checks the rules every kind
shares: an event behind each exemption, consumed once, no timer, the
controls named and no others, the physical limits kept.

**What F1030 replaces, and what is deleted when it lands:**

- The hand class moves (F888) are replaced: a duty is named in the duty
  table, and no class move is needed to let its owner run. The F888
  comment above `class1` in `tools/agents/config/priority_classes.toml`
  goes, and F888 closes.
- F1029's use of the outage claim for the load balancer is replaced:
  Lamport's turns no longer need `--outage F1029`; F1029 closes on its own
  terms.
- The F998 outage claim is explained, and moved onto the claim path: it
  becomes a claim whose event is each message stamped `--outage`
  (`tools/agents/tell.py:main`), consumed by the turn that reads it, not
  inherited. Deleted: the outage branches of
  `tools/agents/admission.py:admit` and
  `tools/agents/admission.py:_headroom_decision`,
  `tools/agents/admission.py:OUTAGE_CEILING` (replaced by the larger of
  the pool's own limit and `tools/agents/admission.py:pool_target`: the
  pool's own limit alone is the 100% that
  `tools/agents/admission.py:OUTAGE_CEILING` is, and would put
  `outage100` back) and the outage special case of
  `tools/agents/foreman_session.py:turn_claims`.
  `tools/agents/admission.py:outage_row` and
  `tools/agents/admission.py:row_is_open_outage` stay: an outage claim still
  needs its row open.
- `--deciding` is explained, not replaced: its pace skip is a claim of
  pacing only whose event is the deciding message. Pacing is a setting
  (`tools/agents/config/admission.toml:pace_week_pools`; russ turned it
  back on 2026-11-17: "Once I use the reset I want the protections
  re-enabled"). What F985 does with
  `tools/agents/admission.py:pace_refusal` on 2026-12-15 is in
  `docs/rules/process/pace-week-pools-until-planning.md`, so F1030
  deletes nothing of it; its mark lift is not a burn control and stays.

## The production path

1. An event is made: `tools/agents/tell.py --duty NAME` (beside `--outage`, in
   `tools/agents/tell.py:main`) or Main's message;
   `tools/agents/deferred_launch.py:idle_pools` telling a launcher; the
   dashboard's reading finding a crossing.
2. `tools/agents/foreman_session.py:queue` stores the message with a
   claim naming the duty and the event's id
   (`tools/agents/admission_policy.py:CLAIMS_ATTR`); a claim inherited from
   the sender's `DCFS_WORK_CLAIMS` loses its exemption fields.
3. `tools/agents/foreman_session.py:turn_claims` gives the turn the duty
   claims of its messages;
   `tools/agents/foreman_session.py:admission_refusal` passes them with
   `--work-claims`.
4. `tools/agents/admission.py:_check` (the `check` subcommand) reads the
   duty table, finds the claims whose event is not consumed and whose
   duty's owner is the turn's coordinator, skips the burn controls on
   the pools the duty controls, and records the ids as consumed with the
   reservation, in one ledger transaction.
5. A refused turn is deferred (`tools/agents/foreman_session.py:defer`)
   and retried by a new message or the sweep with the same claims.

## Tests the implementation needs

Each exercises the production path, in `tools/agents/admission_test.py`,
`tools/agents/foreman_session_test.py`, `tools/agents/tell_test.py`,
`tools/agents/deferred_launch_test.py` and the dashboard's test:

1. `test_duty_turn_passes_pacing_on_a_controlled_pool`:
   `tools/agents/admission.py:_check` (the `check` subcommand) with a
   duty claim whose event is unconsumed, on a pool over its pace line,
   ramp ceiling, displacement witness and chain hold: admitted.
2. `test_duty_turn_paced_on_a_pool_it_does_not_control`: the same claim,
   a turn drawing an uncontrolled pool over its line: refused there.
3. `test_duty_turn_still_refused_by_concurrency_and_screen`: refused at
   the concurrency limit, by a running screen and at the exempt ceiling,
   the larger of the pool's own limit and
   `tools/agents/admission.py:pool_target`. Beside it,
   `test_duty_turn_admitted_between_100_and_a_target_of_115`: a duty turn
   on a pool at 105% of its meter under a target of 115 is admitted (the
   `outage100` known bug).
4. `test_consumed_event_exempts_nothing`: two checks citing one event id;
   the second is paced. And a refused check consumes nothing: a retry is
   exempt.
5. `test_claim_without_event_exempts_nothing`: a duty claim with no event,
   and a turn of the duty's owner with no claim (a timer's turn), are
   paced.
6. `test_unreadable_duty_table_exempts_nothing`.
7. `test_runs_and_sent_messages_inherit_no_exemption`
   (`tools/agents/foreman_session.py`): a turn's `DCFS_WORK_CLAIMS` and
   the claims it stamps on a queued message keep the priority and lose
   duty, outage and event.
8. `test_message_from_exempt_turn_is_not_an_event`
   (`tools/agents/tell.py`, the chain rule).
9. `test_idle_event_stamps_its_episode`
   (`tools/agents/deferred_launch.py:idle_pools`): one event id per
   record, pool and episode.
10. `test_crossing_once_per_line_and_window` (the dashboard reading): a
    reading that dips under the line and crosses again in one window makes
    no second event.
11. `test_outage_claim_is_consumed_per_message`: the F998 path on the
    shared claim path; the outage branches' existing tests move here.

The registry (`tools/repo_shape_models.txt`) names
`formal/admission_combined.tla` and `formal/admission_quota_duty.tla` in
the `admission` gap line, with the other offline references, since
`tools/agents/admission.py` emits no events a trace spec could replay.

## Does it fit one land?

No; two. The first: the duty table, claims with events, admission's
exemption and consumption, `tools/agents/tell.py --duty`, no inheritance
of exemption fields, the outage claim moved onto the same path (tests 1
to 8 and 11). It closes F888 and lets F1029 close. The second: the event
producers beyond messages, the idle-pool event's id and the meter
crossings (tests 9 and 10). Each is reviewable alone, and the first is
useful alone: messages from Main are enough to unblock a duty.

## Open questions for Main

1. Who owns each pool meter's duty, and does a meter's owner control only
   its pool? Recommendation: one owner for all meters (the dashboard's
   owner), controlling only the metered pools.
2. Are a duty's runs (workers it starts) exempt? Recommendation: no. The
   turn decides, and can send work to the free pools; an exempt worker
   would spend a paid pool's whole job cost on one event. The model's
   runs inherit a consumed claim and pass nothing.
3. May a message from one exempt duty turn exempt another duty's turn
   (Lamport telling Erlang of an admission bug)? Recommendation: no, as
   modelled (`chain`); the alternative is a hop limit and a cap on the
   exempting messages a turn may send, which makes the bound
   events x cap^hops and needs its own model cell.
4. Should a turn whose start fails after admission get its event back?
   Recommendation: no; the message stays unread and the next try needs a
   new event, which keeps consumption to one step in one transaction.
5. Admission guarantees eventual admission only to a duty's turn with an
   event (`DutyEventuallyAdmitted`; `witness_ordinary` for the rest). Is
   that the contract the consumers should be held to, so that
   `formal/foreman_inbox.tla` drops `MaxDefers` for an unbounded `Defer`
   whose liveness is conditional on it and every other coordinator's is
   "admitted or reported", and `tools/agents/liveness_scan.py` reports a
   deferral that outlasts a counted number of readings? Recommendation:
   yes; the alternative, a guarantee for every coordinator, means
   admitting ordinary turns past the chain holds or the target, which is
   the exemption the duty table exists to keep narrow.
