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
   module (`admission_policy.py`; no new Python file:
   `docs/rules/style/freeze-python.md`). One entry per duty:

   ```toml
   [[duty]]
   name = "load-balancing"
   owner = "Lamport"            # an efforts roster name
   controls = "*"               # or a list of pool names (pools.toml)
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
   `tools/agents/admission.py:row_is_open` and
   `tools/agents/admission.py:pacing_on` already read it. The owners of
   load balancing and of admission are F1029's and F1030's own words; the
   owners of the pool meters are an open question below.

2. **A turn of a duty passes the burn controls of the pools the duty
   controls, and only those**: pacing
   (`tools/agents/admission.py:pace_refusal`), the reserve-ramped ceiling
   (`pool_target`, which `budget_refusal` and `_headroom_decision` apply),
   displacement by planned work (`priority_refusal`, through
   `tools/agents/admission_policy.py:scarcity_refusal`) and the chain
   holds (`_chain_holds`), all in `tools/agents/admission.py`. On a pool
   the turn draws but the duty does not control, every control applies.
   Still refusing, everywhere: the concurrency limit
   (`concurrency_refusal`), the screen rule (`screen_refusal`), the pool's
   own limit (100% of its meter), the other jobs' reservations
   (`reserved_decision`), marks, the API ledger and freshness. An
   exemption only removes refusals; its ceiling is the pool's own limit,
   never one below the ceiling the pool would apply without it.

3. **Only an event justifies an exemption.** Three kinds:
   - a message to the duty's owner, from outside the exempt turns: from
     Main, from russ, or from a turn that paid the burn controls;
   - the idle-pool event, which the deferred sweep already tells once per
     record and episode (`tools/agents/deferred_launch.py:idle_pools`,
     its memory `IDLE_TOLD`);
   - a meter crossing a line (a pace line, a ceiling, a reserve), once per
     pool, line and window. No producer exists yet: the dashboard's
     meter reading, the one approved timer
     (`docs/rules/process/agent-timers.md`), would compare each reading
     with the last and tell the duties that control the pool. The event's
     identity is (pool, line, window reset), so a meter that dips and
     rises again inside a window does not make a second one.

   A message an exempt turn sends wakes its addressee but exempts nothing
   (the model's `chain` bug shows why: exempt turns would fund each
   other). A timer (a cron row, an agent's own wake, a periodic sweep)
   makes no event. `cron_install.py` already refuses a cron row that
   wakes a coordinator (`tools/agents/cron_install.py:COORDINATOR_WAKERS`,
   `COORDINATOR_WAKER_SUBCOMMANDS`).

4. **An event is consumed once, by the admission that cites it.** A claim
   names the duty, the controls it may pass and the event's id: a
   message's inbox name (`tools/agents/foreman_session.py:queue`), an
   idle episode's (record, pool, episode), a crossing's (pool, line,
   reset). Admission records the id as consumed in the reservation
   ledger, under the same flock and in the same transaction as the
   reservation (`tools/agents/admission.py:_check` holds
   `admission_reservations.transaction` for `reserved_decision`). A cited
   id already consumed exempts nothing. A refusal consumes nothing, so the
   deferred turn's next try (a new message, or the sweep's retry,
   `tools/agents/dashboard_lanes.py:sweep_deferred`) is still exempt: the
   sweep is a timer, but it only retries; it cannot add an exempt turn,
   because the turn it retries cites the same event. A turn reads its
   whole inbox (`tools/agents/foreman_session.py:batch`), so it consumes
   every event waiting for it.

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

The cells: `MC_admission_quota_duty.cfg` (the duty controls `pa` only)
and `MC_admission_quota_duty_all.cfg` (it controls both, and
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
pool's own limit in the model, and the `unlimited` variant shows the shape
of that mistake. Bounds: two pools, two events, one timer wake, one run,
two other jobs (one in the `_all` cells, which keeps the liveness check
small), a limit of two jobs and three units per pool. The burn controls
are an environment bit, so the model says nothing about how pacing or
displacement compute their answer; that is `admission_quota_planning.tla`'s
and the reference models' subject.

The run: the two cells and the nine known bugs, uncached, all passing
(each known bug passes by finding its violation). With the lanes' quiet
Bazel settings the run prints only its summary, so each test's log is
captured beside it from `bazel-testlogs`.

```capture=docs/plan/notes/f1030-quota-duty/captures/bazel-run.log
Executed 11 out of 11 tests: 11 tests pass.
```

The design cell (the duty controls `pa` only) and the `_all` cell (it
controls both; `EventServed` checked):

```capture=docs/plan/notes/f1030-quota-duty/captures/admission_quota_duty_test.log
282604 states generated, 67484 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 17.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 9 and the 95th percentile is 3).
Finished in 14s at (2026-11-17 13:32:19)
tlc_test: TLC exited with status 0
tlc_test: PASS: no error found
```

```capture=docs/plan/notes/f1030-quota-duty/captures/admission_quota_duty_all_test.log
288059 states generated, 69172 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 17.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 9 and the 95th percentile is 3).
Finished in 30s at (2026-11-17 13:32:41)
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

## Main 589: one claim model for the four ways past the burn controls

Today four ad-hoc ways let work past the burn controls:

- **The outage claim** (F998): a claim with `outage`
  (`tools/agents/admission_policy.py:claims`) makes
  `tools/agents/admission.py:outage_row` mark the job an outage's; the
  outage branches of `admit` and `_headroom_decision` then drop pacing,
  displacement and the chain holds and use the fixed `OUTAGE_CEILING` of
  100. The claim is good while the row is open, on every pool, for every
  turn and run that carries it, and it travels:
  `tools/agents/foreman_session.py:turn_claims` takes it from any message,
  not only a deciding one, and every run the turn starts (`run_batch`) and
  every message it queues (`main`) inherits it. Its spend is bounded only
  by the row's closing.
- **`--deciding`** (`tools/agents/foreman_session.py:admission_refusal`,
  `tools/agents/tell.py:main`): a deciding turn of class 1 or of no class
  skips pacing (`tools/agents/admission.py:pace_refusal`), not the
  ceiling. It also lifts a provider's `@non-deciding` mark
  (`mark_refusal`), which is not a burn control.
- **Hand moves between classes** (F888): the class orders the sweep, is a
  fallback priority in the displacement witness, and gates the deciding
  pace skip. Erlang is back in `class3` now
  (`tools/agents/config/priority_classes.toml:class3`).
- **The duty exemption** (this row).

**They are one model.** Work carries a claim; the claim names the
controls it may pass (pace, ramp ceiling, displacement, chain holds),
the pools it may pass them on, and the event that justifies it, which
admission consumes once; its ceiling is the pool's own limit. A duty
claim covers the pools its duty controls; an outage claim covers every
pool; a deciding claim covers pacing only. The model checks the rules
every kind shares: an event behind each exemption, consumed once, no
timer, the controls named and no others, the physical limits kept.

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
  `tools/agents/admission.py:admit` and `_headroom_decision`,
  `OUTAGE_CEILING` (the pool's own limit replaces it) and the outage
  special case of `tools/agents/foreman_session.py:turn_claims`.
  `outage_row` and `row_is_open` stay: an outage claim still needs its row
  open.
- `--deciding` is explained, not replaced: its pace skip is a claim of
  pacing only whose event is the deciding message. Pacing is off
  (`tools/agents/config/admission.toml:pace_week_pools`) and F985 deletes
  `pace_refusal` with that switch on 2026-12-15, so F1030 deletes nothing
  of it; its mark lift is not a burn control and stays.

## The production path

1. An event is made: `tell.py --duty NAME` (beside `--outage`, in
   `tools/agents/tell.py:main`) or Main's message;
   `tools/agents/deferred_launch.py:idle_pools` telling a launcher; the
   dashboard's reading finding a crossing.
2. `tools/agents/foreman_session.py:queue` stores the message with a
   claim naming the duty and the event's id
   (`tools/agents/admission_policy.py:CLAIMS_ATTR`); a claim inherited from
   the sender's `DCFS_WORK_CLAIMS` loses its exemption fields.
3. `tools/agents/foreman_session.py:turn_claims` gives the turn the duty
   claims of its messages; `admission_refusal` passes them with
   `--work-claims`.
4. `admission.py check` reads the duty table, finds the claims whose
   event is not consumed and whose duty's owner is the turn's coordinator,
   skips the burn controls on the pools the duty controls, and records the
   ids as consumed with the reservation, in one ledger transaction.
5. A refused turn is deferred (`tools/agents/foreman_session.py:defer`)
   and retried by a new message or the sweep with the same claims.

## Tests the implementation needs

Each exercises the production path, in `admission_test.py`,
`foreman_session_test.py`, `tell_test.py`, `deferred_launch_test.py` and
the dashboard's test:

1. `test_duty_turn_passes_pacing_on_a_controlled_pool`:
   `admission.py check` with a duty claim whose event is unconsumed, on a
   pool over its pace line, ramp ceiling, displacement witness and chain
   hold: admitted.
2. `test_duty_turn_paced_on_a_pool_it_does_not_control`: the same claim,
   a turn drawing an uncontrolled pool over its line: refused there.
3. `test_duty_turn_still_refused_by_concurrency_and_screen`: refused at
   the concurrency limit, by a running screen and at the pool's 100%.
4. `test_consumed_event_exempts_nothing`: two checks citing one event id;
   the second is paced. And a refused check consumes nothing: a retry is
   exempt.
5. `test_claim_without_event_exempts_nothing`: a duty claim with no event,
   and a turn of the duty's owner with no claim (a timer's turn), are
   paced.
6. `test_unreadable_duty_table_exempts_nothing`.
7. `test_runs_and_sent_messages_inherit_no_exemption`
   (`foreman_session`): a turn's `DCFS_WORK_CLAIMS` and the claims it
   stamps on a queued message keep the priority and lose duty, outage and
   event.
8. `test_message_from_exempt_turn_is_not_an_event` (`tell`, the chain
   rule).
9. `test_idle_event_stamps_its_episode` (`deferred_launch.idle_pools`):
   one event id per record, pool and episode.
10. `test_crossing_once_per_line_and_window` (the dashboard reading): a
    reading that dips under the line and crosses again in one window makes
    no second event.
11. `test_outage_claim_is_consumed_per_message`: the F998 path on the
    shared claim path; the outage branches' existing tests move here.

The model's registry row (`tools/repo_shape_models.txt`, the `admission`
gap line) names this model with the others the gap lists, since
`admission.py` emits no events a trace spec could replay.

## Does it fit one land?

No; two. The first: the duty table, claims with events, admission's
exemption and consumption, `tell.py --duty`, no inheritance of exemption
fields, the outage claim moved onto the same path (tests 1 to 8 and 11).
It closes F888 and lets F1029 close. The second: the event producers
beyond messages, the idle-pool event's id and the meter crossings
(tests 9 and 10). Each is reviewable alone, and the first is useful
alone: messages from Main are enough to unblock a duty.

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
