# Foreman lifecycle contract

`foreman.tla` specifies the requested lifecycle, **not a proof that today's
Python implements it**. `MCforeman.tla` supplies finite scopes. The original
acceptance configurations preceded the model; the added liveness requirements
also failed before their definitions existed, and so did the owner scope
(F447, below). Tooling and conventions follow
[`README.md`](README.md#changing-the-model), `gate.tla`, `GateTrace.tla`, and
`third_party/tlaplus/tlc.bzl`. No Python implementation is changed here.

## Actors and abstraction

- User and Main: `StandDown` atomically represents the user's request arriving
  at Main and Main recording it durably. `Honor(r)` passes it to each run.
- Foremen: `Foremen` is the foremen that launch runs, and `WorkOwner(r)` is the
  foreman whose work run `r` is, always `A`. A foreman launches a run of its
  own with `Admit`; or it defers it with `Hold` (a quota hold) and some
  foreman, the owner or a third party, starts the held run with
  `Start(r, by)`. `launcher[r]` records who launched `r`: the owner after
  `Admit`, `by` after `Start`. The full lifecycle has `A` alone, so there the
  launcher is the owner; the owner scope below adds `B`, the third party.
  `dispatcher` may die once and restart independently of detached run
  owners; it is one dispatcher, not one per foreman.
- Run owners: `status[r]`, `claims`, and `durable`; each run owns recorded
  `(run, role)` child identities, including registration in flight.
- Worker and reviewer: `Reserve`, `Spawn`, `ChildExit`. Both must have been
  launched and exited for normal completion. This is not a review-round model.
- Receivers: Main hears ready, finished and escalation notices; only the run's
  owner, `WorkOwner(r)`, hears its completion, whoever launched it. `Wait`
  registers a blocking channel consumer, with no
  timer. `Deliver` is **receiver acknowledgment**, not successful submission.
- Provider: `Limit` supplies a reset time from a reading when available,
  otherwise from its error. The source parameter represents that availability,
  not an arbitrary choice to ignore an available reading. `ProviderReset`
  advances abstract time; `Resume` is autonomous local work, without Main.
- Merge and clerk services: a dispatched step merges or becomes blocked and
  reported to Main. A queued clerk item lands or is reported to Main.

One full lifecycle, two contenders sharing one lane, and one run of `A`'s
with `B` as a third party are checked separately. The second uses
`ClaimSpec`: it explores both admission orders, including busy refusal,
without multiplying unrelated child states. The third uses `OwnerSpec`
(`MCforeman.tla`, `Foremen <- TwoForemen`): admit, hold, start, refuse, the
two children, completion, delivery, waits and the wake, without stops, quota,
crashes, stand-down or the merge and clerk services. The full lifecycle has
`Hold` and `Start` too, with `A` alone, so a held run meets crashes and
stand-down there (192 more states); a held run is never stopped
(`RequestStop` needs `active`), a gap; with both foremen it passed 263,000
distinct states at depth 16 and hit its 900 s timeout. Branch values 0 and 1
mean fetched main and a tip containing privately reachable commits. Dirty is
an abstract uncommitted change that Git could carry on checkout. Times 1 and 2
witness immediate-next and later resets; these are scope choices, not seconds
or deployment limits. There is one quota event per run, one notice per kind,
one clerk item per completed run, and one identity per child role.

## Properties and fairness

`MC_foreman.cfg` checks types, exclusive live lane ownership, branch/tree
safety, no orphans, correct routing, retention, durable handoff, recorded quota
resets and delivery only with acknowledgment. `RefusalUnchanged` permits only
the refusal result to change. `StopExact` permits signaling only recorded live
children of the stopping run; the signal action cannot repeat an id.

All these temporal properties are checked under `FairSpec`:

| Property | Obligation | Negative configuration in `known_bugs/` |
|---|---|---|
| `StopsFinish` | a requested stop reaps every child and ends | `foreman_stops.cfg` |
| `StandDownHonored` | Main's stand-down ends all runs | `foreman_standDown.cfg` |
| `NoticesEventuallyHeard` | every notice reaches its proper recipient | `foreman_notices.cfg` |
| `EveryMessageAcknowledged` | every generated message gets an ack | `foreman_ack.cfg` |
| `WaitingReceiverReads` | no pending message remains unread by a waiting receiver | `foreman_waiter.cfg` |
| `QuotaEventuallyResumes` | a blocked run self-resumes after reset, or an explicit stop cancels it | `foreman_quota.cfg` |
| `EveryStepEnds` | dispatched becomes merged, or blocked and acknowledged by Main | `foreman_step.cfg` |
| `EveryClaimReleased` | every claim is eventually relinquished | `foreman_release.cfg` |
| `EveryCompletionAcknowledged` | completion reaches the recipient `Owner(n)` names | `foreman_completion.cfg` |
| `OwnerHearsCompletion` | completion reaches the run's owner, `WorkOwner(r)`, even when another foreman started the run (`MC_foreman_owner.cfg`) | `foreman_launcherHears.cfg` |
| `EveryClerkItemEnds` | queued becomes landed, or reported and acknowledged by Main | `foreman_clerk.cfg` |

`OwnerHearsCompletion` names the owner of the work directly, where
`EveryCompletionAcknowledged`, `NoticesEventuallyHeard`, `WaitingReceiverReads`
and `NoticeRouting` all go through `Owner(n)`, the routing function. Until F447
that function sent the completion to the one `Launcher`, so the model assumed
the launcher is the owner, as `foreman.py` does: it wakes the session named by
`DCFS_DISPATCHER_STATE`, the process that launched the run
(`tools/agents/foreman.py:default_wake_cmd`). A wrong routing function
makes those properties wrong with it; `foreman_launcherHears_unseen.cfg`
pins that the `launcherHears` bug passes all of them, and only
`OwnerHearsCompletion` fails.
The owner hears in a turn: `Deliver` is the receiver's acknowledgment, and
`foreman_inbox.tla` models the turn.

Fairness is per run, child identity and message, not just on an aggregate
scheduler, which could starve one identity. Each named WF assumption has an
external or scheduling obligation:

- `Restart` and `Wakeable`: eventual dispatcher recovery and an external
  redrive. Once enabled, these stay enabled in the single-crash scope.
- `ProviderReset`: a fair **environment** step; provider time cannot freeze
  before a promised reset. `Resume` is local scheduling, not a wake relayed
  by Main.
- `Wait` and `Deliver`: a live receiver services its blocking channel.
- `Reserve`, `Spawn`, `Signal` and `ChildExit`: local work is scheduled,
  registration finishes, signals are sent and cooperative children exit.
- `Admit` or `Refuse`, `Honor`, `EndStop` and `Complete`: runnable local work
  is scheduled, including admission decisions and persisted stand-down.
- `Admit`, `Refuse` or some `Start(r, by)` are one fairness condition for the
  three, so a hold ends. A held run is eventually started, by
  its owner or a third party (the quota it waited on returns, or another
  foreman releases it), or refused. `Hold` itself has no fairness: like a
  quota event, it need not happen. `OwnerHearsCompletion` then needs only
  `WF` on `Wait(A)` and on `Deliver` of the completion: the owner, once
  available, takes a turn that reads its channel. No SF: `OwnerSpec` has no
  crash, so a waiting owner stays waiting and the delivery stays enabled; in
  the full lifecycle the paragraph below holds for `Start` as for `Admit`.
- `Merge`, `Report`, `Clerk` and `Release`: downstream services finish or
  report failure and clean up ownership.

WF suffices because enabling conditions persist until the action is taken
or superseded by termination. Availability stabilizes after one outage;
repeated intermittent availability would require SF on delivery plus
recurring receiver availability, outside this finite model. Optional crash,
quota, stop and user events are not required to occur.

Step and clerk reports have distinct message identities, separate from an
earlier escalation. `EveryStepEnds` and `EveryClerkItemEnds` require the
corresponding report's own acknowledgment and receipt by Main. The focused
`foreman_{alias,fresh}_{step,clerk}_report_test` targets first acknowledge an
escalation, then generate a report without delivering it. The alias mutants
violate `FreshStepReport` or `FreshClerkReport`; fresh variants keep the new
report pending and unacknowledged. Each kind occurs at most once per run in
this scope; repeated reports would need an additional sequence identity.

Quota liveness does not force resurrection of a deliberately stopped run:
stop explicitly records `cancelled`. Without stop, blocked must reach resumed;
completion cannot bypass a pending quota event. Liveness permits scheduling
delay after reset, not indefinite idleness or an exact wall-clock deadline.

The passing configuration keeps TLC's deadlock check enabled. Negative
liveness configurations disable that check **only to isolate temporal
counterexamples** from the same mutant's terminal deadlock.

### Admission reuse

`foreman_admission_test` reuses `gate_env_test` (all gate invariants,
`EveryGateEnds`, and deadlock freedom) and the existing nested-invocation
deadlock witness. This is an assume/guarantee boundary, **not** a synchronized
product or refinement proof: a child's admission obeys the existing gate
contract and does not synchronously nest another metered gate. No copy of the
gate algorithm is introduced. `ChildExit` abstracts eventual external work,
including admission; arbitrary application deadlocks are not proved absent.

## Premises and their executable limitations

Every environment premise has a negative configuration under `limitations/`:

| Configuration (`foreman_*.cfg`) | Removed premise and resulting failure |
|---|---|
| `disk` | durable state is not lost on dispatcher death; `HandoffDurable` fails |
| `externalGit` | no external branch mutation outside the claim; `BranchSafe` fails |
| `reusedId` | recorded child identities are stable, not recycled PIDs; `StopExact` fails |
| `uncooperative` | signaled children eventually exit; `StopsFinish` fails |
| `ignored` | Main's recorded stand-down is serviced; `StandDownHonored` fails |
| `noRestart` | dead dispatcher eventually restarts; notice liveness fails |
| `noWake` | recipients eventually become available; notice liveness fails |
| `noRedrive` | an external event redrives a saved notice; notice liveness fails |
| `noReset` | the provider eventually reaches its promised reset; quota liveness fails |
| `unfair` | runnable actions are fairly scheduled; stand-down can silently stall |

Service fairness for merge, clerk, claim release, channel consumption and local
resume is also made falsifiable by their individual known-bug configurations
in the property table. Atomic claim/preflight, durable outbox creation and
stable routing are implementation obligations, not assumed conclusions: the
`claim`, `refusal`, `volatile`, `lost`, `routing` and `unacked` mutations remove
them. Scopes, unsupported events and abstraction choices below are not claims
about an unbounded real system.

## What the counterexamples say about the checkout

These are TLC traces projected onto the relevant fields (the full traces are
printed by each named Bazel test). They are contract counterexamples, not
recorded production executions.

| Variant | TLC trace | Code connection |
|---|---|---|
| `checkout` | initial `private=TRUE, branch=1`; `Admit`: `branch=0`; `BranchSafe` fails | Original unconditional foreman reset; still present in `tools/agents/setup_lane.py:120-121`. Today's `foreman.py:1043-1079` guards extra commits, so this is not a claim that its guard is absent. |
| `dirty` | initial `dirty=TRUE, private=FALSE`; `Admit`: `carried=TRUE`; `TreeSafe` fails | `foreman.py:1081-1106` checks commits but has no dirty-tree preflight before checkout. Git may carry nonconflicting changes. |
| `refusal` | unsafe initial tree; `Refuse`: `fetched=TRUE`; `RefusalUnchanged` fails | `foreman.py:1051-1056` fetches before deciding to refuse; FETCH_HEAD/remote bookkeeping can change even if the worktree and branch do not. The requested strict refusal contract is stronger. |
| `claim` | run 1 admits; run 2 admits in the same lane; `LaneExclusive` fails | `setup_lane.py:113-121` scans then fetches/checks out without a durable atomic lane claim; `foreman.py:3180-3192` calls branch setup directly. A scan is not the model's atomic refusal gate. |
| `unacked` | admit ready; Main waits; wakeable; delivery erases pending and records heard while `acked={}`; `DeliveredOnlyAcknowledged` fails | `wake_orchestrator.py:108-111,180-182` treats OpenCode exit 0 as success and clears the queue; `foreman_session.py:136` clears it after successful CLI execution, not a message-id ack. |
| `quota` | worker starts; `Limit(reset=2)`; worker exits; provider advances to 2; infinite stuttering with `quota=blocked` | `foreman.py` reads quota and errors but `foreman_session.py:117-137` returns after failure. No autonomous reset subscription/resume is implemented there. The mutant specifies that missing mechanism, not a reproduction of an actual provider log. |
| `noRedrive` | a generated notice remains pending forever although scheduling is fair | `wake_orchestrator.py:154-156` replays saved notices on the **next** notice. Eventual replay of the last notice needs an external event. |
| `launcherHears` | `A` waits; `Hold`: `held`; `Start(1, "B")`: `launcher=B`; both children run and exit; `Complete`; `Deliver`: `heard` has the completion with `B`; stuttering, `A` never hears; `OwnerHearsCompletion` fails | The S2a release (2026-11-03 03:09Z): Lamport started Floyd's held deciding review from his own session, the completion woke Lamport and Floyd idled 7 hours. `tools/agents/foreman.py:default_wake_cmd` wakes the launcher's session; F448 passes the owner instead. |

The orphan, routing, lost-notice and volatile-state variants reinstate the
incident classes in the brief; they are regression mutations, not newly
discovered failures of the detached-run implementation.

Observed full passing search: 952,456 generated / 202,008 distinct states,
depth 29, with all invariants and temporal properties checked (F447); the
owner scope (`foreman_owner_test`) generated 3,274 states, 892 distinct. This is
finite model checking, not an unbounded proof.

## Trace validation and missing production events

`ForemanTrace.tla` replays an explicit sequence of
`<<action, run, role-or-notice, recipient-or-reset>>` events. It allows **no
hidden lifecycle actions** between records. `MCforemanTrace.tla` has synthetic
fixtures; the `trace_foreman*` tests check a complete lifecycle, error-derived
quota reset, and rejection of another run's child signal, a misrouted notice
and resume before reset. Deadlock at a fixture position is rejection.
`trace_foreman_third_party_test` replays the S2a release with the completion
heard by the owner `A` (`start`'s fourth field is the foreman that starts it,
`B`); `trace_foreman_launcher_hears_test`, the same events with the completion
heard by the launcher `B`, as `foreman.py` delivered it, is rejected. Both set
`Foremen <- TwoForemen`.

Journals and the older fixtures name the completion's recipient `Launcher`
(the C++ outbox writes it so, `foreman_outbox_test` and the `_misrouted`
journal). `ForemanTrace.tla` reads that name as `A` (`Named`): no journal
records a `hold` or a `start`, so a journal's launcher is its owner. A journal
with a third-party start needs the recorder to write the owner's name and the
`start` event, and the owner as the recipient of a delivery; F448 records
them, and until then this mapping is a gap.

Covered actions: admit, hold, start, refuse, reserve, spawn, stop, honor,
signal, exit, stopped, complete, escalate, deliver/ack, standDown, crash,
restart, wakeable, wait, limit, reset, resume, release, merge, report and clerk
(landed outcome). The explicit stop occurs in the rejected wrong-id fixture;
normal cleanup uses Main's stand-down. The exhaustive model also explores clerk
reporting. External branch writes and recycled ids are limitation actions, not
recorder events. Refusal of dirty/private initial states is checked
exhaustively, not reconstructed by the clean-start trace fixtures.

The run's other records are **not sufficient to reconstruct these traces**:

- `foreman.py:3577-3591`: `run.pid` and redirected `run.log` identify a detached
  owner, not a serialized record of claim acquisition/release or child ids.
- `foreman.py:939-1009,3250-3283`: ledger and token records summarize sessions
  and cost, not pre/post Git refs, dirty-tree state or refusal side effects.
- `foreman.py:1538-1620`: child registration/signaling/reaping is in memory;
  there is no ordered event stream for the registration/stop race.
- `foreman_session.py:84-90` appends raw CLI events, and
  `wake_orchestrator.py:198-200` logs route/outcome. Neither supplies stable
  message ids plus receiver acknowledgments. Queue files are snapshots that
  are removed on success, not an acknowledgment history.

`foreman.py` now writes `journal.jsonl` in each run's `--out` directory
(`RunJournal`): the events below, one JSON array per line in the shape
`ForemanTrace.tla` replays, plus the child's pid as a fifth element the model
ignores. The `foreman_test` runs that export their journals
(`DCFS_FOREMAN_JOURNAL_DIR`) run in the genrule `//formal:foreman_journals`,
which turns each journal into the module `ForemanJournal`;
`trace_foreman_journal{,_stop,_no_reserve}_test` replay a clean orchestrated
run's journal, a stopped run's, and the clean one without the worker's
`reserve` (rejected: a `spawn` without its `reserve`) with the existing
`tlc_test` rule and `trace_tests/foreman_journal.cfg`. The model has one run,
so a journal is one run's; the model's `run` is always 1.

Recorded now, at the point foreman performs them:

- `admit`: after the branch is set up and the quota checks passed. Foreman
  takes no lock on the lane, so this is the model's claim by name only:
  `LaneExclusive` cannot fail on a journal of one run.
- `reserve` before and `spawn` after the fork in `start_child`, with the
  model's role (`worker` for the worker and fix rounds, `reviewer` for the
  reviews); `exit` once foreman has seen the child exited (a reap at the end of
  each role's turn, before the next `reserve`, before `complete`).
- `stop`, `signal` (before the `killpg`, only for a child still alive),
  `exit`, `stopped` and `release` in the SIGTERM/SIGINT handler.
- `complete` when the run ended without error, and `release` after its
  summary and ledger row.

Still missing, because today's foreman cannot produce them:

- `refuse`: foreman's refusals (quota, the Go job cap, the reserve, a branch
  with unmerged commits) leave no journal, and `TraceInit` starts every lane
  clean, so the model cannot replay a refusal of an unsafe lane.
- `limit`, `reset`, `resume`: foreman refuses a run on a low quota and fails
  one on a usage-limit error; it never waits for a reset and resumes.
- `honor`, `standDown`, `escalate`, `crash`, `restart`, `wakeable`, `wait`,
  `deliver`, `merge`, `report`, `clerk`: the actors are Main, the dispatcher,
  the orchestrator and the clerk. The end-of-run wake is a command whose exit
  status says it was submitted, not that a receiver heard it; the notices
  `ready`, `complete` and `finished` appear inside `admit` and `complete`,
  not as events.
- A failed end (the error path of `finish`, which still ends the run's use
  of the lane, so its `release` is unrecorded too: the model's `Release`
  needs a final status and a failure is none), a child whose `Popen` raised
  (a `reserve` with no `spawn`), and the exit of a child that foreman never
  waited for are unmodeled: the journal has no event for them.
- Git preflight state (reachable refs, dirty tree) and message ids.

What a journal does not fit, which is the point of replaying real runs:
`Complete` needs both roles launched and `Reserve` allows each role once, so
a `--single` or `--read-only` run (no reviewer), a failed run, and a run with a
fix round or a second review (a second `worker` or `reviewer` `reserve`) are
rejected by the model as it is (`Complete` and `Reserve` in `foreman.tla`;
not replayed here). The model's "not a review-round model" note
above is now a gap between the model and the code, not only a simplification.
Journals of two runs on one lane would need a shared journal; each run has its
own `--out`.

### The C++ foreman's journal

`tools/agents/foreman_cc` (`foreman launch`, `foreman stop`) writes the same
line, `["spawn",1,"worker","",PID]` (protobuf's JSON, so no spaces; `RunJournal`
uses `separators=(",", ":")` for the same bytes, and `foreman_test` and
`foreman_journal_test` pin the same events to the same bytes), to
`journal.jsonl` in its run directory. `foreman_launch_test` runs the binary
with fake workers and exports its journals; `//formal:foreman_cc_journals`
makes them modules and the `trace_foreman_cc_journal*_test` targets (clean,
`_refused`, `_stop`, `_outlive` and the rejected `_no_reserve`) replay them
with the same `tlc_test` rule and configuration (`MCforemanJournalRefused.tla`
has the two runs of a refused launch on one lane). What the C++ records that
`foreman.py` cannot:

- `admit` only after the lane's claim (`flock` on `<lane>/.foreman.lock`, held
  by the run owner for its life; the file is untracked in the lane's root,
  which the preflight does not count as dirty) and the read-only preflight; a
  launch of a held lane appends `refuse` as run 2 to the holder's journal and
  changes nothing else, so `Refuse` and `RefusalUnchanged` are replayed on a
  real run. A refusal for a dirty lane writes nothing, so it has no journal: the
  trace model starts every lane clean.
- A run ends (`complete` or `stopped`, then `release`) only when every child it
  recorded has exited (`NoOrphans`); a child that outlives its launcher keeps
  the run, and the claim, alive (`trace_foreman_cc_journal_outlive_test`).

The durable outbox (`tools/agents/foreman_outbox.cc`, not yet wired into the
owner) records `escalate` when it enqueues an escalation and `deliver`, with the
message's run, its notice kind and its recipient, when the receiver
acknowledges: the model's `Deliver` is the acknowledgment, so there is no
separate `ack` event. It records nothing for the notices the owner's `admit`,
`complete` and `stopped` already generate, for a delivery nobody acknowledged
(the message stays pending), or for a death notice to Main, which the model has
no notice for. It refuses to deliver a model notice to anyone but `Owner(n)`.
`foreman_outbox_test` exports journals (`$DCFS_FOREMAN_JOURNAL_DIR`) that
`//formal:foreman_outbox_journals` makes modules and the
`trace_foreman_outbox_journal*_test` targets replay: a clean delivery
(`_`), one with no acknowledgment (`_unacked`), a report delivered after the
launcher's crash and restart (`_restart`) and the clean journal with the
completion heard by Main (`_misrouted`, rejected). The test records the
owner's events before and the launcher's `wakeable`, `wait`, `crash` and
`restart` itself: nothing in the foreman observes the launcher's dispatcher.

A role runs as a turn of a backend (`tools/agents/foreman_backend.h`; stage 4a
is `foreman_opencode.h`): the owner asks the backend for the command, reserves
and spawns the child, reaps it, and has the backend read the child's output into
`<role>.result.json`. Two events are the owner's and not the model's:
`turn_failed` (the CLI exited non-zero or reported an error) and
`no_job_complete` (it ended cleanly without a `JOB-COMPLETE` line), each with
the role, after that child's `exit`. The run goes on to the next role (design
note section 3: a turn ending is a journal event, never an exit), so a journal
with one is a run the model cannot replay: `ForemanTrace.tla`'s `Action` has
`OTHER -> FALSE`. Not changing the model is stage 4a's choice; a one-line case
that leaves the state unchanged for these two actions would admit them, and is
left to the maintainer. A refused model (`opencode`'s forbidden providers, a
name that is not provider/model) is refused before the `reserve`, so no child
is recorded for it. A shell role of a fake worker records neither event, even
when it exits non-zero, so its journals replay as before. The
`opencode session export` checks of foreman.py (the provider that answered,
the directory) are not ported: the export would be a second child of the same
role, and `Reserve` allows each role once.

A run with a mode (`LaunchSpec.mode`, F108 slice 1: `--mode=orchestrator`, the
default of `foreman launch`, `single` or `read-only`; `turns` is the lifecycle
above and what the journals of this section were recorded with) also ends with
its files and records an event after each, none of them a model action
(`ForemanTrace.tla` rejects a journal that has one, as with `turn_failed`):
`history_checked` (after the worker's turn, with `history1.out`),
`report_written` (a read-only run's `report.md`), and after `complete`
`tokens_written`, `summary_written` and `ledger_added` (the row added through
`dashboard_lanes.py ledger add`; a row or a dashboard refresh that fails is
reported and records nothing). A run that fails
(the worker's turn failed or said no JOB-COMPLETE, a write run whose worker
made no commit above the base (F203), a history check that failed) records no
`complete` and no `release`, as `foreman.py` does: the model has no failed end.
`RunOwner` returns the reason, and `summary.md` has it under `## error`.

Still not recorded: `limit`, `reset`, `resume`, the other messages (`report`,
`merge`, `clerk`), and a second
refusal (the journal's refused launch is always run 2, one per journal). A
descendant of a child that the child leaves running after it exits is not
waited for on a normal end (a stop signals the child's whole group).

No exporter or validator executable is added; a validator that runs on all
journals of a directory must be C++, like `tools/gate_trace_validate*`.

**Finite-trace validation cannot establish liveness**, fairness, future resets
or eventual message delivery. TLC checks those on the finite model's infinite
behaviors instead.

## Targets and non-goals

Added targets are `foreman_test`, `foreman_claim_test`,
`foreman_admission_test`,
`foreman_{alias,fresh}_{step,clerk}_report_test`,
`foreman_owner_test`, `foreman_launcherHears_unseen_test`,
`known_bug_foreman_{checkout,claim,dirty,orphan,routing,lost,volatile,refusal,ack,quota,step,release,completion,launcherHears,clerk,stops,standDown,notices,unacked,waiter}_test`,
`limitation_foreman_{disk,externalGit,reusedId,uncooperative,ignored,noRestart,noWake,noRedrive,noReset,unfair}_test`, and
`trace_foreman{,_wrong_id,_routing,_error_reset,_early_resume,_third_party,_launcher_hears}_test` and
`trace_foreman_journal{,_stop,_no_reserve}_test`, and the
`trace_foreman_cc_journal*_test` and `trace_foreman_outbox_journal*_test`
targets above.
All TLC rules are registered with the existing spec checker.

Not modeled: Git's object graph, reflogs, remote failures or worktree merge
algorithm; unbounded lanes/runs/messages/review rounds; repeated provider
limits/outages; wall-clock precision; loss of durable storage; run-owner
SIGKILL or machine power loss; arbitrary descendants escaping their recorded
process group; PID reuse without a stable handle; model output correctness;
actual merge/clerk filesystem transactions; channel duplicates, ordering or
exactly-once processing; or a synchronous product with Bazel admission.
Main has one fixed identity and every run one owner, `A`; a launcher other than
the owner exists only in `OwnerSpec`, which leaves out stops, quota, crashes,
stand-down and the services, so a third-party start is not explored with
those. Route reconfiguration and one dispatcher per foreman require a larger
model. Unmodeled events must not be
silently accepted as stuttering by any future production validator.
