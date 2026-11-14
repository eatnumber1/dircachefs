# F941 admission service: work record

Scope: the first production fairness slice after landed F892. Main message
369 includes cross-pool dependency conservation in this slice; unrelated
placement optimizations and e414fea00 remain separate. Allocated by
`f-number allocate`; branch `admission-bounded-wait` starts from current main.

## Failing first

The finite-service model's fixed-burn configuration fails despite a
single job fitting the physical pool:

```capture=docs/plan/notes/f941-admission-service/captures/model-red.log
Error: Invariant BoundedWait is violated.
Error: The behavior up to this point is:
State 1: <Initial predicate>
/\ active = {}
```

Production tests were added before changing production behavior. Separate
excerpts from the captured run show the three missing behaviors:

```capture=docs/plan/notes/f941-admission-service/captures/production-red.log
AssertionError: True is not false
```

```capture=docs/plan/notes/f941-admission-service/captures/production-red.log
AssertionError: 'kleinrock' != 'gray'
```

The same capture records the missing `--queued-at` argument. These failures
are intentional regression evidence, not a claim that production is fixed.

## Model extension

`formal/README-admission-service.md` states the finite-burst envelope and
an explicit parametric mathematical argument for every finite wait value,
including zero when its envelope permits it. The argument is not labelled
as a machine-checked unbounded proof. The model has single-slot,
multi-tick service, transitive inheritance, shared exempt reservations,
online arrivals and bounded dispatch gaps. It does not use future
arrivals to choose dispatch.

The positive configurations and single-mechanism negative configurations
are checked by the captured `model-green.log` run. Production regressions
are still red at this stage; no production implementation or GATE result
is claimed here.

The extended model also retains an `unbounded-service` counterexample:
the first blocking turn keeps running, so an otherwise feasible finite
wait fails. This checks the necessity of a real service-duration contract,
not just the existence of a parameter named for one.

After adding that counterexample and correcting one split Markdown code
span, the complete formal suite plus the repository-shape check passed:

```capture=docs/plan/notes/f941-admission-service/captures/model-checked.log
Executed 12 out of 700 tests: 700 tests pass.
```

The preceding `model-suite.log` run failed the documentation shape check;
it is retained as a failed run, not passing evidence. The production
regressions remain intentionally red; this is not a production-ready tip.

Parameter sourcing correction (Main 364-367): the hour in F515 is Main's
idle-flag threshold, not an admission-wait bound set by russ.
`MaximumWatcherWaitSeconds = 3600` remains unsourced as a wait bound;
the subsequently proposed class waits were withdrawn. There is no review
by russ to choose these values. Waits must be derived from feasible work,
service, dispatch and quota windows, not chosen constants. The next
implementation must preserve
original queue age and reconcile outstanding reservations, not treat
point estimates as hard bounds or reset waiting time on each refusal.

## Operational contract decision

This is not a request to fill in arbitrary wait numbers. Two production
interfaces do not currently supply the model's prerequisites:

- `foreman_session.py:Turn.run` consumes CLI output and waits without a
  maximum service duration. A running CLI can hold the per-session turn
  lock while a dependent request remains queued indefinitely.
- `admission.py:cost_estimate` explicitly produces an estimate, not a cost
  bound. A test of one launch against the latest meter is not an atomic
  reservation for concurrent exempt launches before the next reading.

A draft that only forwarded queue age, inspected the current message mark
and compared an optional cost bound against the meter was not retained as
production implementation. In particular, acknowledgment deletes the mark
and inbox files while a Claude/agy turn may still run, so that approach
would lose inherited identity in the real lifecycle. Passing isolated
tests would not establish the requested outcome.

Main message 369 resolves this: the production guarantee is conditional
on explicit finite service, demand and dispatch bounds. A breach records
and reports the bound, excess and turn/job owner. There is no preemption
in this slice; resumable service and preemption are tracked in F946 for a
separate model before code. No timeout, magic maximum cost, class promotion
or age-based exemption was authorized. Main message 370 subsequently
closes the priority question: unrelated lower-priority work may wait
indefinitely if higher work fills its pool. Conservation across quota
dependencies, not class-wide bounded wait, is the slice's top-level intent.
A coordinator turn must carry the work and expiring-quota claims it unlocks.
The old finite-burst theorem remains conditional historical evidence, not
the production acceptance property.

## P1/P2 production scope after Main message 370

The smallest production path is queued work, its prerequisite coordinator
or review/land turns, eligible quota windows and claims, shared own-pool
reservations, admission, execution and reconciliation. A prerequisite
inherits the work's priority and the available spend and expiry it unlocks.
Pace refusal needs evidence that the refused quota will still be spent
before expiry; current burn alone is not that evidence. Admit fit surplus
work without regard to its lower priority, while preserving preferred
spend under actual scarcity. Exempt work consumes the same shared budget.

The class table remains a temporary fallback priority input, not a reserved
share or coordinator-wide exemption. F948 replaces coordinator classes
with priority from the concrete work. No aging or chosen wait constants
are added. Any turn bound is derived from the quota-unlocking dependency
schedule; unrelated lower-priority service has no unconditional promise.

Main message 371 identifies the denied write as a local capture copied
with Bazel's read-only mode and authorizes rewriting it. The three copied
test logs were rewritten with headers, leaving the captured output intact;
no permissions outside the lane were changed.

## P1/P2 model chunk

F948 is allocated and written. `admission_quota_reference.tla` now gives
an independent finite schedule reference with repeated quota windows,
zero-length instantaneous opportunities, arrivals, complete cross-pool
dependencies, slot occupancy and jointly feasible alternative routes.
Separate real counterexamples exercise withholding fit lower-priority
work (P1) and ignoring preferred work when quota is scarce (P2).

The reference is intentionally not presented as a production algorithm:
it sees input arrivals in advance. Its P1 oracle is Pareto conservation
over pool/window spend; conflicting expiry tradeoffs still need explicit
ordering, and continuous consumption needs correspondence to provider
meters. Those limits are stated in its README. No class-wide wait guarantee
or production entitlement was added. Accounting, online admission and
breach reporting remain unfinished; this chunk is not at GATE.

The whole formal suite, repository-shape check and inbox suite pass:

```capture=docs/plan/notes/f941-admission-service/captures/quota-chunk-checks.log
Executed 13 out of 712 tests: 712 tests pass.
```

The full fast tooling run is **not** green: its sole failure is the
existing red-first exempt-cost accounting regression; production admission
has not yet implemented shared reservations. The capture-header check now
passes. The run is retained rather than reported as a passing style gate:

```capture=docs/plan/notes/f941-admission-service/captures/tools-chunk-checks.log
Executed 14 out of 180 tests: 179 tests pass and 1 fails locally.
```

Coder checklist: red-first evidence and exact expected counterexamples
are retained; no assertions were weakened, no timers or retries added,
and the coverage baseline is unchanged. The production path remains
incomplete, so full-green tooling, new production error-path coverage,
online correspondence and final review are not claimed for this chunk.

## Transport continuation after Main message 369

The earlier acknowledgment regression replaced `Turn.run` but omitted
that method's setup of `DCFS_DISPATCHER_STATE`. Its failure on the draft
implementation was therefore not evidence that the real CLI lost its
session. The replacement now supplies the session exactly as `Turn.run`
does. The corrected test still fails on the old sender lookup:

```capture=docs/plan/notes/f941-admission-service/captures/inheritance-fixture-red-test.log
AssertionError: Lists differ: ['church'] != ['gray']
```

With `sender_of_environment` reusing `foreman.run_coordinator` after
checking session registration, the full inbox suite passes:

```capture=docs/plan/notes/f941-admission-service/captures/transport-green.log
Executed 1 out of 1 test: 1 test passes.
```

This also checks the original queue-age regression. It does not establish
production bounded wait or shared reservations. The draft remains local
until the full slice's model, accounting, breach reporting and checks pass.

Delegated: none; no worker jobs started or given a deciding bypass.

## Window accounting chunk after Main messages 372-374

F949 records the per-provider meter-lag measurement and its access blocker.
The denied external sources were not read or copied. Main 374 authorizes
all providers to remain coverage uncertain, with each charge held only
until its own recorded window reset. No measured lag value is claimed.

`admission_reservations.transaction` now holds one shared stable-file lock
across reading, reconciling, checking every selected pool and publishing
charges. `admission.reserved_decision` checks whole-job envelopes, never
substituting the rate estimate. Exempt and warm work use the same escrow;
outstanding charges also reduce the remaining legacy pace budget. The
original exempt-cost regression and the additional reserved-headroom
regression fail on the old code and pass with the implementation.

```capture=docs/plan/notes/f941-admission-service/captures/accounting-red.log
AssertionError: True is not false
```

The shared-pace regression separately exposed counting reservations only
at the ceiling but not against the budget rate:

```capture=docs/plan/notes/f941-admission-service/captures/shared-pace-red.log
AssertionError: True is not false
```

Tests cover simultaneous checks, idempotent retry, mismatched IDs, complete
multi-pool charging or refusal without partial escrow, independent resets,
zero windows, invalid/missing envelopes, corrupt ledger input, publication
failure, and uncertain-coverage report fields. The report includes provider,
reservation, owner, recorded age and current age; events survive expiry.
All holds are reported, whether or not their work has completed, so no
completion inference or loop is required by the uncertain policy.

The accounting model retains a real counterexample against releasing a
completed reservation just because another meter observation exists.
Positive zero-, unit- and longer-window cells check conservation of held
charges, ceiling safety and reporting. Its README gives a parametric
conditional argument and states the launch-cost versus streaming-cost gap.

The first tooling run found long lines and an agent-guard fixture that
needed an explicit fake envelope and isolated ledger; both are corrected
without changing its expected outcomes. The first formal-suite build found
the new module missing from foreman's raw-script runfiles; it is now data
beside the admission script. Failed captures are retained as failures.

The initial chunk's missing-envelope refusal was subsequently withdrawn by
Main 376/378; see the correction below. No production cost default was
invented. This is accounting infrastructure, not a claim that production
envelopes have been sourced or that P1/P2 online admission is complete.
The next coherent chunk is that online decision and quota-claim inheritance;
general service/demand/dispatch breach reporting follows it. No running
turn was preempted and no global coordinator class table was removed.

Final fast tooling checks on the accounting diff:

```capture=docs/plan/notes/f941-admission-service/captures/accounting-final-tools.log
Executed 24 out of 181 tests: 181 tests pass.
```

The final formal/inbox/accounting suite reports all targets passing, cached
on that final invocation (earlier accounting and suite captures record the
executed runs). This is not presented as a fresh execution of every target:

```capture=docs/plan/notes/f941-admission-service/captures/accounting-final-suite.log
Executed 0 out of 717 tests: 717 tests pass.
```

Coder checklist for this chunk: no new timer or retry loop, no invented lag
or cost default, no weakened expected result, and no coverage-baseline
change. Fast tooling passes. Host-only ledger tests exercise the production
CLI and its real file lock; no product/QEMU coverage percentage is claimed.
The accounting contract and remaining online/streaming correspondence are
explicit above and in the ledger model README; no completed F941 outcome
or deployment is claimed before those obligations and final review.

## Missing-envelope correction after Main messages 376/378

The actual runtime permission comes from foreman's approved read trees,
not project configuration. Main's 40e3160c9 reverted the ineffective project
permission change. No dashboard reads or copies were attempted in this
chunk, and no permission change or rebase is being made before Main's
notice that the runtime fix has landed.

The obsolete expectation that a missing envelope refuses work was changed
first, with Main's ruling cited and a Weakens trailer explaining that
requirement change. Ordinary, exempt and zero-window cases genuinely failed
against the committed fail-closed code:

```capture=docs/plan/notes/f941-admission-service/captures/missing-cost-red.log
AssertionError: 3 != 0
```

Admission now selects an explicit envelope or a cited measured maximum for
the exact pool/job kind. A missing maximum admits otherwise-fit work
uncharged and records `cost unbounded` with pool, job and owner, rather than
pretending its cost is zero or returning NOT_CAPACITY for that absence.
The report distinguishes these events from coverage-uncertain escrow.

The explicit measurement-artifact interface is tested with synthetic
samples: largest versus median, pool/kind matching, explicit kind, source
and observation/read time provenance, future/uncited/unavailable evidence,
measured zero versus absent measurement, and explicit-envelope precedence.
There is no implicit external file read or claim that real dashboard costs
have been measured. The adapter/measurement remains for the authorized-data
chunk after Main's landing notice.

The model names unknown-cost jobs and records their breach instead of
claiming unconditional ceiling safety for unbounded consumption. Known-cost
cells retain ceiling safety; unknown-cost cells check conditional safety,
reporting and non-refusal in ordinary and zero-length windows. The model's
refuse-unknown mutation is retained as an expected counterexample.

The broader legacy pace, class-share and missing-meter rules are not being
presented as the finished P1/P2 online admission policy. That policy is the
next coherent chunk; cost/lag measurement follows the runtime-access fix.

Additional red-first edge checks cover unknown cost after existing charges
have filled the ceiling (not otherwise-fit capacity), and retrying already
priced work after its measurement artifact becomes unavailable. The latter
keeps the original reservation and provenance instead of treating absent
evidence as a changed-work ID. Their red captures are
`missing-cost-full-red.log` and `missing-cost-retry-red.log`; the original
known-cost reservation constraints remain in place.

Final fast tooling checks:

```capture=docs/plan/notes/f941-admission-service/captures/missing-cost-final-tools.log
Executed 24 out of 181 tests: 181 tests pass.
```

Final formal/inbox/accounting suite (all cached on this last invocation;
earlier captures retain the executed runs):

```capture=docs/plan/notes/f941-admission-service/captures/missing-cost-final-suite.log
Executed 0 out of 720 tests: 720 tests pass.
```

Coder checklist: the changed missing-cost expectation is explicitly
authorized by Main 376/378 and explained by the tests-first commit's
Weakens trailer; known-cost safety assertions remain unchanged. No timer,
retry loop, measurement claim or coverage-baseline reduction was added.
Host-tool CLI/model checks pass; no product guest-coverage percentage or
deployed P1/P2 outcome is claimed. Delegated: none; no delegation lane assigned.

## Online P1/P2 admission chunk (Erlang, finished by Main)

Erlang wrote this chunk until the ChatGPT Plus five-hour window ran out at
07:19 PST; Main finished and committed it (russ, 2026-11-14: "get your
hands dirty ... don't let it stall again"). Burn, pace, class shares and
queue age no longer refuse otherwise-fit work; the ceiling (with russ's
reserve), freshness, marks and concurrency remain. A refusal for scarcity
needs a witness: ready, committed, pinned preferred work with a cost bound
and a service time that fits before expiry (`admission_policy.py`). Work
claims carry priority and expiry through prerequisite turns and survive
acknowledgment. The reds, one per behavior:

```capture=docs/plan/notes/f941-admission-service/captures/online-policy-red.log
AssertionError: Tuples differ: (1, 'admission: a job queued for one goes first: priority 1 queued earlier\n') != (0, '')
```

```capture=docs/plan/notes/f941-admission-service/captures/online-claim-red.log
AssertionError: Lists differ: [] != [{'owner': 'worker', 'priority': 1, 'pool'[63 chars]0Z'}]
```

```capture=docs/plan/notes/f941-admission-service/captures/online-expiry-red.log
AssertionError: 0 != 1
```

`agent_guard_test`'s fast-burn case expected the old refusal; it now
expects a pool below its ceiling to admit both an ordinary and a deciding
subagent, the authorized change (Main 370/379), not a weakening of what
the hook checks.

```capture=docs/plan/notes/f941-admission-service/captures/online-main-tools.log
Executed 12 out of 181 tests: 181 tests pass.
```

**Open before GATE (Main's ruling):** nothing in production yet marks
queued work as committed with a cost bound, so landed as it stands this
policy refuses only at the ceiling. The witness's source is the work
actually queued: deferred launches and pending inbox messages, each priced
at the measured maximum for its pool and job kind (F949, after the
dashboard read lands). Not a forecast of future arrivals: holding quota
for work that has not arrived is a reserved share, which russ's goals rule
out (no reserved share, no aging); unrelated lower work may wait only
behind preferred work that is queued and fits before expiry.

## The real queue feeds the witness (Main)

No production caller passed `--queued`, so admission never saw waiting
work (the old priority refusal was dead in production too). A turn's
admission check now names the sessions directory and its own session:
each other session with messages waiting in its inbox is queued work for
every pool of its model, ranked by the waiting messages' work claims or
else the coordinator's fallback class, and priced at the measured maximum
of a waiting turn (`turn/cold`: points and service seconds). A session
with no such measurement is left out, since unknown cost is no evidence.
Measurements carry `service_seconds` beside points.

```capture=docs/plan/notes/f941-admission-service/captures/queue-red.log
AttributeError: module 'admission_policy' has no attribute 'CLAIMS_ATTR'
```

```capture=docs/plan/notes/f941-admission-service/captures/queue-wiring-red.log
ValueError: '--queued-from-sessions' is not in list
```

```capture=docs/plan/notes/f941-admission-service/captures/queue-tools-green.log
Executed 12 out of 181 tests: 181 tests pass.
```

Still open before GATE: the producer of the measurements (F949: points
and service seconds per pool and job kind, from the dashboard's data and
the turn logs) and the default path admission reads them from. Until then
no waiting turn is priced, and the witness has no candidates.

## F949 measurement: ChatGPT Plus (Main, read 07:35 PST)

Sources: `~/.cache/dcfs-dashboard/pools_history.json` (ChatGPT Plus rows,
read 2026-11-14 07:35 PST) and Erlang's turn log
`~/.cache/dcfs/foreman-20.session.json.turns.jsonl` (opencode
`step_finish` events, timestamped, with token counts). From the
five-hour window's reset at 13:25:34Z to its exhaustion at about 15:19Z
Erlang was the only Plus consumer: Lamport and Kleinrock, the other Plus
coordinators, ran no turn (their last turns 00:42 PST and 11-13 05:04
PST), and no worker ran on Plus.

- **What the meter counts.** The five-hour meter is proportional to
  cache-read tokens: used_pct over cumulative cache reads was 1.74 to
  1.81 % per million at each of eight readings (mean 1.773, coefficient of
  variation 0.014). Against fresh tokens (input, output, reasoning) the
  ratio wandered from 29 to 46 % per 100k, so fresh tokens are not the
  unit. A turn's cost is its steps times its context.
- **Meter lag.** Shifting the token sums earlier by 60, 120, 300, 600 and
  900 s worsened the fit (cv 0.032, 0.144, 0.356, 0.894, 0.248); 0 s fits
  best. The Plus meter lags spend by under a minute, well inside its
  16-minute reading interval: a completed reservation is covered by the
  next reading.
- **Week against five-hour.** Over the same span the weekly meter rose 14
  points (63 to 77) while the five-hour rose 89: 0.157 of the five-hour
  rate.
- **Turn maxima.** Nine turns; the largest read 18.2 M cached tokens over
  1642 s and 70 steps: about 32 five-hour points and 5 weekly points. The
  longest service was that turn's 1642 s.

Not measured yet: Claude pools (Claude turn logs carry no timestamps, the
F949 follow-up), and the other pools. The producer that writes these as
`version: 1` samples is the next chunk.

### The producer's method (Main's ruling, for the next chunk)

- **Where it runs.** In the dashboard refresh that already folds each
  reading into `pools_history.json` (`dcfs-dashboard-refresh.timer`,
  `dashboard.py`), right after the fold: the measurement is a function of
  the new reading, so it adds no timer and no polling. It writes
  `~/.cache/dcfs-dashboard/cost_measurements.json` (`version: 1`), which
  `foreman_session` passes to admission as `--cost-measurements`.
- **Rate per pool.** For each pool, the opencode turn logs of the
  sessions whose model maps to it (`pools_of`) give timestamped
  `step_finish` cache reads. Over the reading intervals of the current
  and last window (same `resets`, meter not falling), rate = the sum of
  the meter's rises over intervals that had logged reads, over the sum
  of those reads. A rise with no logged read is an unlogged consumer and
  is reported, not fitted.
- **Samples.** Each logged turn (steps split by a gap) becomes a
  `turn/cold` sample: points = its cache reads x the rate,
  service_seconds = its span, source = log, turn start and the rate's
  intervals, observed_at = the turn's end, read_at = the reading used.
  The maximum is what admission charges.
- **Lag.** Per pool, the shift (0, 60, 120, 300 s, ...) whose ratio
  varies least; under the reading interval, a completed reservation is
  released at the next reading after its end plus that lag, else it stays
  held to the reset as now.
- **Claude pools.** No sample until their turn logs carry end times (the
  follow-up row); until then a Claude turn is unpriced, which is no
  evidence and refuses nothing.

## The measurement producer (Main)

`admission.py measure` fits each pool's points per cached read from the
quota history and the logged opencode steps of the sessions whose model
draws on it, and writes a `turn/cold` sample per logged turn
(`admission_reservations.measure`). The dashboard refresh runs it right
after it folds the readings, into
`~/.cache/dcfs-dashboard/cost_measurements.json`, and `foreman_session`
passes that file to admission. `foreman_session` now stamps each turn's
start and end in the turn log for every backend, which gives `measure`
real turn boundaries (a gap guess remains only for older, unstamped logs)
and gives Claude turns the span their result lines lack.

```capture=docs/plan/notes/f941-admission-service/captures/measure-red.log
AttributeError: module 'admission_reservations' has no attribute 'measure'
```

```capture=docs/plan/notes/f941-admission-service/captures/measure-cli-red.log
argparse.ArgumentError: argument command: invalid choice: 'measure' (choose from check, reservation-report)
```

```capture=docs/plan/notes/f941-admission-service/captures/turn-stamp-red.log
AssertionError: Lists differ: [] != ['start', 'end']
```

```capture=docs/plan/notes/f941-admission-service/captures/turn-split-red.log
AssertionError: Lists differ: [10.0, 10.0, 10.0] != [10.0, 20.0]
```

```capture=docs/plan/notes/f941-admission-service/captures/measurements-wiring-red.log
ValueError: '--cost-measurements' is not in list
```

```capture=docs/plan/notes/f941-admission-service/captures/refresh-measure-red.log
TypeError: Env.__init__() got an unexpected keyword argument 'sessions'
```

```capture=docs/plan/notes/f941-admission-service/captures/producer-tools-green.log
Executed 29 out of 181 tests: 181 tests pass.
```

A dry run on the real data (07:40 PST, before any turn was stamped)
fitted ChatGPT Plus five-hour at 2.38e-6 points a cached read over 36
intervals, with 193 points of rise in intervals with no logged read
(workers on Plus, whose runs write no session log, and the gap guess);
the week at 3.79e-7. Claude pools: no rate until stamped Claude turns
carry reads (their result lines' usage), the next step.

Still open before GATE: Claude turn reads from result usage between the
stamps; lag-based release for measured pools; the review.

## Claude result usage inside completed turn stamps (Erlang)

Rebased onto origin/main after Main 382/383. The obsolete dashboard
permission commit and its cancelling revert were both dropped; Main's real
runtime read-tree change is retained. Main's online policy, queue feed and
measurement producer are preserved, not reimplemented.

Main 381's next chunk is implemented in `admission.py:claude_turn_events`:
Claude `result.usage.cache_read_input_tokens` is accumulated between a turn's
start and end stamps, attributed to its end, and mapped to the session's
configured pools. Assistant usage is not added a second time. Fresh input,
output and cache-creation tokens are not substituted for cache reads. Missing
or reversed boundaries and invalid counts produce no sample. Historical
unstamped Claude results remain unpriced: file mtime is not a turn timestamp.
`MeasurementTest.test_claude_result_reads_are_charged_at_the_stamped_turn_end`
checks points, service duration, end-time attribution and no double counting;
the adjacent invalid/incomplete test checks the no-evidence cases.

Failing first:

```capture=docs/plan/notes/f941-admission-service/captures/claude-reads-red-detail.log
AssertionError: Lists differ: [] != [10, 20]
```

The existing producer computes rates and sample maxima from these events;
no measured provider rate or lag is invented by this change. The reservation
ledger's known/unknown measurement contract is unchanged. This does not
establish that Claude quota is proportional to cache reads in real data, nor
does it establish meter coverage: lag-based release remains a separate chunk.
No dashboard measurement was run in this chunk.

Coder checklist: red-first regression captured; existing host-only tool
targets used; no new timer, retry, numeric policy bound, test weakening or
coverage-baseline change. Full tooling results are in `claude-reads-tools.log`;
focused admission/accounting/inbox results are in `claude-reads-green.log`.
No product guest-coverage percentage is claimed. GATE is still pending lag
reconciliation and final full checks. Delegated: none; no delegation lane
assigned.

## Measured-pool completion and lag reconciliation (Erlang)

Claude measurement was committed as `9b349dbf9`. Main 384 clarified that
Bazel's read-only copied test logs are lane artifacts, not access denials;
captures now use `cp --no-preserve=mode`. The real dashboard read also
succeeded in this turn (`quota.json`); no new empirical lag fit is claimed.

`Ledger.complete` records an end without releasing anything. Coordinator
drainers pass a fresh batch reservation ID to both admission and the
`reservation-complete` CLI after the CLI ends. Crashed/missing completion
paths remain held. A later admission transaction observes the meters and
reconciles before computing shared headroom: a charge releases only with
cited pool-specific coverage evidence and a nonfuture, same-window meter
at or after completion plus that lag. Repeated completion cannot backdate
the end. Other pool charges retain their own independent reset behavior.

The producer preserves valid coverage calibrations separately from cost
samples. Its seed cites Main's F949 under-a-minute Plus five-hour observation
as 60 seconds; no weekly or Claude lag is inferred from that observation.
This is an empirical conditional bound, not a provider guarantee or chosen
wait constant. Each release records a durable `meter covered` event with
provider, pool, reservation, owner, source and the relevant timestamps.

Failing first (the accounting API, followed by completion-wiring and
producer-preservation reds in the adjacent captures):

```capture=docs/plan/notes/f941-admission-service/captures/lag-release-red-detail.log
AttributeError: 'Ledger' object has no attribute 'complete'
```

The integration test
`ReservationTest.test_covered_completion_releases_headroom_inside_the_lock`
(named `..._inside_the_admission_lock` in the captures) checks that
completion alone still refuses a new charge, then a covering meter plus
evidence admits exactly the available point. Direct tests cover
unmeasured pools, invalid/future evidence, wrong-window and future meters,
and duplicate completion. The non-Claude caller also now names the producer's
`turn/cold` job kind; otherwise its own samples never priced its turns
(`turn-kind-red-detail.log` records the missing flag).

`formal/admission_meter_coverage.tla` separates the environmental measured
coverage assumption from the release action. `ReleaseSafe` and `CeilingSafe`
are checked for measured and unknown coverage; the trust-completion mutation,
three jobs of cost 2 under a ceiling of 4, must violate `CeilingSafe`
(Hamming 412). The model charges cost at launch and omits resets;
the existing ledger model and production tests cover own-window expiry.
It does not prove empirical lag bounds or automatic detection of their breach.

Coder checklist: red-first API, CLI, producer and caller regressions retained;
existing host-tool and TLC targets used; no timer, retry, coverage-baseline
reduction or weakened expectation. Explicit calibrations were chosen over
treating a rate fit or newer meter as coverage. No running turn is preempted.
Final tooling and formal/inbox/accounting captures accompany this chunk.
GATE/review and deployment remain separate. Delegated: none; no delegation
lane assigned.

Full suite result: 722 of 723 targets passed; `//formal:trace_gate_test`
timed out at 300 seconds with no progress diagnostic in its log. Both
`lag-final-suite.log` and `lag-trace-timeout-detail.log` retain the failure.
No unchanged retry or claim that the full suite passed was made. GATE is
blocked on diagnosing that timeout (or improving its observability), not on
the new coverage models, whose measured, unknown and counterexample targets
passed. The lag mechanism still relies on its explicitly cited empirical
bound; automatic detection of calibration breaches remains open.

## Trace timeout investigation and diagnostics (Main 388)

Main reports a cached green at main tip `565d5cd23`. The lane's gate
checkout remains outside this session's allowed directory; no workaround
was attempted. Comparison instead used git objects in the lane and Bazel's
dependency query (`trace-input-comparison.log`). Before instrumentation,
`formal/BUILD.bazel` differed only by added admission targets: neither
`trace_gate_test` nor its wrapper or trace model changed. No admission
model is in its dependency closure. Its unit-test target still runs
`bazel_gate_test`, not the new admission tests. The only changed source/data
paths in that closure are `priority_class.py` and its class TOML: comments,
the removal of `SHARES` and the equivalent `(1, 2, 3)` iteration, with no
change to class values or lists. This establishes no added admission-model
work inside the trace target; it does not establish the timeout's cause or
prove that host load caused it.

The validator did have a concrete observability defect: `RunTest` captured
all unit output until child exit, and `Validate` announced no trace before
starting its JVM. A blocked child could therefore leave an empty timeout
log. The new host-only FIFO regression captures diagnostics while each
fake child is still blocked; it uses no sleeps, timeout assertions or speed
threshold. Its first working red:

```capture=docs/plan/notes/f941-admission-service/captures/trace-progress-red-detail.log
AssertionError: 'running test:' not found in ''
```

The validator now streams the unit child's output, requests verbose test
names and writes phase/trace markers to stderr before waiting. TLC's result
output remains captured for the existing semantic judgment. No model,
acceptance property or Bazel hang guard was weakened or increased.
The instrumented `trace_gate_test` executed successfully; all 17 validator
consumers (including known-bug rejection cells and merge traces), plus the
new regression, executed and passed (`trace-progress-consumers.log`). The
first instrumented full trace log is `trace-progress-executed.log`.

The original 300-second timeout remains historical evidence. This is a
non-reproduction with a tested observability ratchet, not a claim that the
underlying hang or a load-dependent defect was proved fixed. A future
timeout will name its active phase/test/trace. No unchanged failed test was
rerun simply to obtain a pass.

Coder checklist: (1) yes, deterministic red-first host-tool regression;
(2) yes, existing subprocess capture API and formatter docs read;
(3-7) yes, no statistical inference, timer, retry or new numeric bound;
branches and claims tied to the regression and captured graph comparison;
(8) no copied limit or durable scratch dependency; (9) yes, Abseil reference
read; (10) no guest-coverage claim for this host-only tool, baseline untouched;
(11) tooling capture is `trace-progress-tools.log`; (12-13) commit records
the failing-first run and actual checks, and this note preserves limitations.
Delegated: none; no delegation lane assigned.

Next is Main 385-387's model-first dependency chunk: jointly reachable
co-drawn supply (including independently replenishing windows and continuous
zero-window service), dependency-derived coordinator reservations and
expiring-work claims, then production. The earlier categorical prohibition
of reservations is superseded for measured dependency-derived reservations;
fixed class shares remain excluded. GATE is still after that chunk.

## Dependency funding reference extension (Main 385-389)

The broader `git diff 565d5cd23 -- formal/ tools/` was inspected from this
lane; the gate checkout was not accessed. It adds the previously described
admission models and tooling, plus the diagnostic ratchet. It supplies no
evidence that an admission model is run inside `trace_gate_test`; the saved
dependency comparison still answers that question. No causal timeout claim
is added by the broader diff.

This chunk is the requested **model-first** part of the dependency work.
`formal/admission_dependency_reference.tla` extends the existing P1/P2
oracle, with four tiny cells and two counterexample mutations. The original
reference genuinely failed the new co-drawn physical-safety assertion before
the fix (`dependency-joint-red-detail.log`). The base reference now debits
all `Draws(job, route)` meters, while preserving singleton behavior for its
older fixtures. Greedy coordinator spend strands otherwise reachable future
zero-window supply and fails P1; a short-only supply calculation claims and
reserves unreachable quota when the co-drawn longer meter is depleted.

The independent worker-supply calculation enforces each meter's own windows
and shared job occupancy, but excludes the coordinator's resource so a full
coordinator pool cannot hide the breach. Funding is the symbolic measured
ratio input times the joint supply that still needs coordinator turns before
the coordinator reset. Already-funded work is credited against that same
supply, avoiding duplicate funding for interchangeable work. Claims carry
the current worker window's priority/expiry; future instantaneous service
can require funding even though it cannot donate an expiry across ticks.
Derived breach records name both pools. `formal/README-admission-quota-reference.md`
maps the checked properties and explicit scope.

The ratio is a fixture input, not a new production estimate: this bounded
oracle has one homogeneous profile, equal worker ranks, one distinct turn
per normalized unit, and known finite demand/deadlines. It is not a proof
for shared prerequisite amortization, competing profiles, unknown arrivals
or unbounded continuous service. No production reservation is created by
this commit. Production still needs role/model-chain discovery, cited
per-profile coordination cost measurements, conditional supply/service
envelopes, shrinking durable reservations, claims and stranded-pool reports.
Unmeasured cost or service must remain reported uncertainty, not an invented
fixed share or wait constant.

Final formal/inbox/accounting aggregate: 729 targets pass (8 executed on
the final invocation), in
`dependency-final-suite.log`. An additional red exposed closure-only priority
inheritance from blocked workers (`dependency-inheritance-red-detail.log`):
the extension now uses the same joint-reachability oracle for priority donors.
Its `NoUnreachableInheritance` assertion checks the depleted-pool case.
The targeted model
run and its red/counterexample captures are adjacent. The tooling capture is
`dependency-final-tools.log`. No gate checkout, deployment or GATE occurred.
Coder checklist: red-first independent safety check and both mutation traces
retained; host TLC is the existing formal-test pattern; no runtime timer,
retry, statistical estimator, policy constant, test weakening or coverage
baseline change. The fixture enumeration removes only impossible
arrival/deadline/route choices and unobservable unscheduled-route duplicates,
not legal schedules in the stated fixture. Delegated: none; no delegation
lane assigned.

## Production dependency inputs, first green slice (Main 390)

`admission_dependencies.py` adds the production-side primitives behind the
reference's joint supply calculation. `worker_routes` reads the existing
parsed role chains, retaining all co-drawn pools per model and merging
duplicate model capabilities across roles instead of counting the same
model twice. Model alternatives remain separate profiles, not additive
independent pool supplies.

`joint_supply` takes a worker profile's whole-unit cost vector and positive
service envelope, fresh quota readings, current held charges, and the
coordinator's reset horizon. It computes a serial launch schedule on a known
single-slot route, respecting each co-drawn pool's own replenishment clock.
The local zero-window case is bounded by its slot/service capacity, not an
infinite quota. A depleted co-drawn pool lasting to the horizon proves zero
reachable supply even if another input is unknown. Missing cost, meter,
period or service is otherwise uncertainty (`units: null`), not a fabricated
zero supply or fixed reservation. Output batches compact repeated launches
without omitting their timing constraints; the test independently expands
them and checks every start.

The initial CLI unit-target red is `dependency-supply-red-detail.log` (the
dependency module did not exist). A subsequent smallest-positive-float
service test exposed an arithmetic overflow; its red is
`dependency-supply-numeric-red-detail.log`. It now reports arithmetic
uncertainty rather than crashing or inventing a capacity limit.
The instantaneous-fit regression is captured in
`dependency-supply-instant-red-detail.log`. An independent enumeration checks
all 144 small combinations of zero/positive shorter windows, longer windows,
used quota, service durations and horizons against the compact supply planner.

This is deliberately a first committed green point, not activation of the
whole dependency policy. The imported production helper is not yet connected
to generated claims/reservations in `reserved_decision`. Multi-slot supply,
dynamic dependent reserves, role ownership discovery and measured funding
episodes still require integration. This slice does not claim a measured
ratio, a complete global allocator, or readiness for GATE. Existing launch
accounting and decisions remain unchanged. Delegated: none; no delegation
lane assigned. Final tooling capture: `dependency-inputs-tools.log`.

## Linked funding measurements (Erlang on GPT-6.1, committed on Opus)

Main 391 asked for coordinator funding measured from stamped turns. Each
turn stamp now carries the originating batch reservation, coordinator,
session state, model and backend; a worker run's `tokens.json` carries the
coordinator turn and state that launched it (`DCFS_TURN_RESERVATION` also
survives a deferred re-run). `admission_funding.py` reads completed stamped
episodes and the worker usage linked to them by those exact identities, and
`admission.py measure` writes `funding` samples (coordinator points per
completed worker session, worker cost per pool, the rate calibration's
intervals) beside the cost samples. Unlinked, mixed-profile, incomplete,
future or unrated evidence is reported as uncertain, never apportioned.
The reds: `funding-red-detail.log` (no module), `funding-tokens-red-detail.log`
(no origin in `tokens.json`), `funding-origin-red-detail.log` (no identity in
the stamp), and the adjacent cli, deferred, evidence, local, future-rate,
refresh and model-origin captures; `funding-foreman-full-red-detail.log` is
two foreman fixtures that needed an isolated ledger, then green
(`funding-foreman-fixture-green.log`).

The session's last red, a test pooling a coordinator's unlinked planning
turns into the cost per worker, was withdrawn before commit: Main 392 makes
the unit a dependent job and attributes only the stamped turns that launched,
read, reviewed or landed it, and leaves unattributable turns unknown. Its
capture was deleted with it. Main 392-393's unit (points per dependent job,
tokens converted at the current seat's rate) and chains are the next chunk;
this commit still prices per worker session at the episode's own pool.
Final tooling: `funding-final-tools.log` (182 of 182). Delegated: none.

## Chain and seat-move model (Main 392-393, Erlang on Opus)

`formal/admission_chain_reference.tla` models a two-level coordinator chain
and seat moves between admission checks; see its section in
`formal/README-admission-quota-reference.md`. Red first: the one-hop policy
(the dependency reference's single coordinator pool, and production's
current per-episode funding) fails `ChainConservation`, and pricing at the
configured seat fails `ReservationFollowsSeat` after a move:

```capture=docs/plan/notes/f941-admission-service/captures/chain-one-hop-counterexample.log
Error: Invariant ChainConservation is violated.
```

```capture=docs/plan/notes/f941-admission-service/captures/chain-config-seat-counterexample.log
Error: Invariant ReservationFollowsSeat is violated.
```

The chain policy passes three cells (metered two-level, free top level,
slot leaves), and two witness targets show
the fixture strands supply and re-homes a priced reservation. Main 395: the
refused `cp` from `bazel-testlogs` in the previous turn was the Bash guard;
these captures were read with Read and written with Write. Delegated: none.

## Chain funding in production, first green point

`tools/agents/admission_chain.py` follows `admission_chain_reference.tla`:
`dispatch_tree` reads the efforts roster's `sub-foreman of NAME`, `chain`
walks it (a cycle or an unnamed parent is no chain), `seat` reads a
coordinator's pools from its live session state (model and backend),
`points_per_job` prices provider-neutral tokens per job at the seat pool's
fitted rate, and `fund` reserves every level for the jobs the whole chain
reaches and names each level whose own pool strands the workers' supply.
Unknown cost, rate, supply or quota reserves nothing and is reported. The
tests mirror the model's cells (two-level, shared pool, free level, slot
leaves, seat move). Red:

```capture=docs/plan/notes/f941-admission-service/captures/chain-funding-red.log
AttributeError: module 'admission_chain' has no attribute 'fund'
```

Not yet wired: admission does not read these reservations, and the inputs
(demand per chain, leaf supply in jobs, tokens per job per level) are the
next chunk. Delegated: none.

## Turn origins: the links chain funding attributes along

A message now records, beside its sender, the sending turn's reservation
(`user.dcfs.sender_turn`) and, for a run's completion wake, the run's
directory as its job (`user.dcfs.job`; `foreman.wake_orchestrator` sets
`DCFS_JOB`). A turn's start stamp carries `origins`, one
`{sender, turn, job}` per message of its batch (`turn_origins`), kept out
of the environment of what the turn starts. With the worker's
`tokens.json` (its launching turn) these give the links Main 392-393 asks
for: dispatch (Brooks's turn to Gray's), launch (Gray's turn to its runs)
and read (a run's end to the turn that reads it). Red:

```capture=docs/plan/notes/f941-admission-service/captures/chain-origins-red.log
KeyError: 'DCFS_JOB'
```

Not yet: the measurement that walks these links into tokens per job per
level, review and land links (a GATE message names no job), and admission
reading the chain reservations. Delegated: none.

## Tokens per dependent job, per coordinator seat

`admission_chain.tokens_per_job` walks the links: a turn's jobs are the
runs it launched (`tokens.json`), the runs whose results it read (an origin
naming a job) and the jobs of the turns its messages dispatched (an origin
naming it as the sending turn, with no job). Each coordinator's attributed
reads are divided by the union of its attributed jobs; a turn linked to no
job is counted as unattributed and left out (Main 392: unknown, not
spread). A run's follow-up launch from the reading turn is that turn's job,
not the first launch's. `admission.py measure` writes the result as
`funding.chain`, keyed by the roster name of the session that paid (not
the coordinator a turn ran as), in cached-read tokens so admission prices
them at the live seat. `funding.read_jobs` takes each run's launching turn
from `tokens.json` whatever the worker's backend. Reds:

```capture=docs/plan/notes/f941-admission-service/captures/chain-tokens-red.log
AttributeError: module 'admission_chain' has no attribute 'tokens_per_job'. Did you mean: 'points_per_job'?
```

```capture=docs/plan/notes/f941-admission-service/captures/chain-measure-red.log
KeyError: 'chain'
```

Review and land turns (Hamming's) are not yet linked to the jobs they
review: a GATE message names no job, so those turns count as unattributed
until it does. Delegated: none.

## Chain reservations at admission, and stranded supply

`admission.py check --chain-from DIR` funds every coordinator chain in the
roster before it decides. For each deferred launch it walks the launcher's
chain, reads each level's pool from its live session file, prices the
level's measured tokens per job at that pool's fitted rate, and calls
`admission_chain.fund` with the pools' remaining quota (target less used
less ledger reservations) and the worker pool's joint supply up to the
earliest reset among the paying seats. Chains are funded one after another,
each from what the earlier ones left. What a level holds is added to the
pool's use for any other caller, and the refusal names the holder; the
holding coordinator's own session spends it. Where a level's pool binds
below the leaf's own supply, `Ledger.stranded` writes a `stranded quota`
breach event (owner, pool, chain, window end, stranded and reachable
jobs), once per window, updated on repeat. `foreman_session` and
`foreman.py` (under a dispatcher) pass `--chain-from` with the dispatcher
state's directory, and `foreman.py` the cost measurements. Reds:

```capture=docs/plan/notes/f941-admission-service/captures/chain-admission-red.log
SystemExit: 2
```

```capture=docs/plan/notes/f941-admission-service/captures/chain-callers-red.log
ValueError: '--chain-from' is not in list
```

Open limits: chains are funded in (leaf, model) order, not russ's order of
work; a deferred worker of a chain whose leaf shares a seat pool may be
refused by its own chain's hold (only the holding coordinator is exempt);
demand counts deferred launches only; review and land turns stay
unattributed. Delegated: none.

## Leaf supply for k-slot and metered routes (Main 397)

The GATE inventory found that `joint_supply` gave a supply only to a
single-slot route: Ollama Pro (three slots) and every metered pool (no slot
limit) came out unknown, so no chain with such a leaf held anything. The
dependency reference now has a `_kslot` and a `_metered` cell, checked
against `ClosedFormSupply`, production's formula at time 0
(`formal/README-admission-quota-reference.md`, "k-slot and metered
leaves"). `joint_supply` now starts k jobs per measured service interval
on a k-slot route, and on a metered route every job its joint quota reaches
before the end, without needing a duration. A route with both takes the
fewer. A slot limit with no measured duration, or a route with neither a
slot limit nor a retained quota, stays unknown. An unknown chain now
writes a durable `funding unknown` event (`Ledger.funding_unknown`) giving
the chain, the leaf and the reason, `joint_supply`'s included, instead of
being dropped. Reds:

```capture=docs/plan/notes/f941-admission-service/captures/leaf-supply-red.log
AssertionError: 'unbounded' not found in 'joint supply currently requires a single-slot envelope'
```

```capture=docs/plan/notes/f941-admission-service/captures/funding-unknown-red.log
AssertionError: Lists differ: [] != [('gray', ['brooks', 'gray'], 'chain:gray:worker/m')]
```

The second red expected the chain top-first; the ledger lists it
leaf-first, as the stranded events do, and the test now expects that.
Delegated: none.

## Main as the root of every chain (Main 400), and roster errors (A1)

Pacing kept Max from running dry before its reset, because Main and the
deciding reviews run on it. Main 400 recasts that as a dependency
reservation: `admission_chain.chain` ends every chain at `main`, whose seat
is the claude provider. `admission.py measure --main-transcripts DIR`
reads Main's cached reads in the measured span from its Claude Code
transcripts (`admission_funding.read_main`). Each assistant message counts
once, because a message is written once per content block with one usage;
its per-iteration counts are used, since the top-level count is then 0;
side chains are left out. Those reads become one session-level turn,
`session:main`. Main's messages name the sender `main` and no sending turn,
so a turn whose origin names only that sender is one Main dispatched, and
Main's tokens per job are its reads over the union of those turns' jobs.
The dashboard passes the projects directory's entry for the main checkout
(`admission_funding.main_transcripts`). Unreadable transcripts leave Main's
cost unknown, and then every chain is `funding unknown`, reported, holding
nothing. A roster error row (a cycle or an unknown parent) now carries its
chain, so it is reported as `funding unknown` instead of crashing the
ledger write and refusing every check (Hamming 402, A1). The model is
`formal/admission_chain_reference.tla`'s `_main` cell and its `rootless`
known bug. Reds:

```capture=docs/plan/notes/f941-admission-service/captures/main-root-red.log
AssertionError: Lists differ: ['gray', 'brooks'] != ['gray', 'brooks', 'main']
```

```capture=docs/plan/notes/f941-admission-service/captures/main-dashboard-red.log
KeyError: 'main_transcripts'
```

The ChainFundingTest fixture gained Main's claude pool and measured tokens,
and the funding-unknown test now expects `main` at the end of the chain.
Delegated: none.

## Fix round 1, formal (Hamming 403)

`PriorityInherited` could not fail: dispatch wrote the very value it
checked. Dispatch now records `DispatchPriority`, and the property checks
it against `InheritedPriority`, derived upward through the dependents
instead of downward from each owner (`ReachableInheritedPriority` in the
dependency cells). The known bug `no-inherit` dispatches the coordinator
at its own class 3 while the worker that waits on it is class 1:

```capture=docs/plan/notes/f941-admission-service/captures/quota-no-inherit-counterexample.log
/\ starts = [coordinator |-> 0, worker |-> -1, later |-> -1]
/\ plan = [ coordinator |-> [pool |-> "turn", at |-> 0],
  worker |-> [pool |-> "worker", at |-> 1],
  later |-> [pool |-> "turn", at |-> 2] ]
/\ dispatchedPriority = [coordinator |-> 3, worker |-> 0, later |-> 0]
```

The meter coverage model now has `TypeOK`, ceiling 4 and a witness that a
second job launches only after the first's release; the trust-completion
counterexample is captured, and so are those of the service model's
inheritance, exempt and unbounded known bugs
(`formal/README-admission-reservation-ledger.md`,
`formal/README-admission-service.md`). The `_multi` chain cell took 51 s
of the 60 s short timeout at two moves, so it takes one, as `_main` and
`_shared` do. The six chain cells pass uncached (the capture also
holds each cell's state count):

```capture=docs/plan/notes/f941-admission-service/captures/chain-cells-green.log
Executed 6 out of 6 tests: 6 tests pass.
```

and then `_multi` again, at one move:

```capture=docs/plan/notes/f941-admission-service/captures/chain-cells-green.log
Executed 1 out of 1 test: 1 test passes.
```

The single-chain limit, `ClosedFormSupply` at time 0 only and the online
witness rule are rows F959, F960 and F961. Delegated: none.

## The Claude week ramp (Main 411)

Main 411: the Claude week's ceiling is its target less the reserve times
the share of the time left until the last 24 hours before the reset; in
those 24 hours the reserve is 0 and the ceiling 99. The rule text, on
F958's branch (`docs/rules/process/pace-claude-quota.md` in lane-31, read
2026-11-14):

> Until Thursday the ceiling is the pool's `target` (95%, `pools.toml`)
> less his `reserve` (10 points, set in `~/.config/dcfs/pools.toml`) times
> the share of the time left until Thursday; from Thursday his reserve is
> gone and the ceiling is 99%, as close to 100% as fits without reaching
> the hard limit. The week resets Friday 00:00 PT now, so "Thursday" is
> read as the last 24 hours before the reset (Main's reading of his
> words).

`admission.pool_target` takes the 24 hours and the 99 from the pool keys
`ramp_hours` and `ramp_target`. Red first, the old ceiling 96 hours before
the reset:

```capture=docs/plan/notes/f941-admission-service/captures/ramp-ceiling-red.log
AssertionError: 89.28571428571429 != 90.0 within 5 places (0.7142857142857082 difference) : 96
```

## Fix round 2 (Hamming 412-414)

A local pools file replaces the seed's pool list whole, so russ's Claude
week had no ramp; `admission.read_pools` now takes the ramp keys from the
seed's pool of the same name when a pool sets neither. Leaf supply used the
fixed `target`, 4 points short of the ramp's 99, so a ramping pool is now
unknown supply, as a reserve pool already was. Red first:

```capture=docs/plan/notes/f941-admission-service/captures/ramp-local-supply-red.log
KeyError: 'ramp_hours'
FAIL: test_a_ramping_pool_is_unknown_supply_like_a_reserve_pool (__main__.DependencySupplyTest.test_a_ramping_pool_is_unknown_supply_like_a_reserve_pool)
AssertionError: 10 is not None
```

An event whose reservation was held for over a week was dropped at the
first check after its release: retention ran from its first sighting. It
now runs from the last check that saw the reservation held (`seen`):

```capture=docs/plan/notes/f941-admission-service/captures/retention-release-red.log
AssertionError: Lists differ: [] != [('coverage uncertain', 'held')]
```

`StrandingReported` now also requires every level priced in a binding
pool to be reported. The known bug `one-breach`, which reports one, passed
the invariant without that conjunct:

```capture=docs/plan/notes/f941-admission-service/captures/chain-one-breach-red.log
tlc_test: FAIL: expected TLC to report a violation (exit status 12 or 13), got 0
```

The meter coverage known bug inherited the ceiling of 4, under which two
jobs of cost 2 cannot overspend; it now has three jobs and must fail
`CeilingSafe`. The chain counterexamples are recaptured after the chain
model change. `formal/admission.tla` drops the burn budget and the
deciding exemption that F941 removed from production, and the model
registry lists the reservation ledger and the chain, funding, policy and
dependency modules.

## Fix round 3 (Hamming 418, Main 419)

The two meter coverage cells now have three jobs, so `CeilingSafe` can
fail in them; both pass:

```capture=docs/plan/notes/f941-admission-service/captures/meter-coverage-three-jobs-green.log
tlc_test: PASS: no error found
== admission_meter_coverage_unknown_test
```

The chain counterexamples are recaptured uncached at the tip, after the
`one-breach` lines moved `Check` and `Move`, and `one-breach` has its own:

```capture=docs/plan/notes/f941-admission-service/captures/chain-one-breach-counterexample.log
/\ breaches = {[level |-> "top", pool |-> "plus", stranded |-> 1]}
```

F888 moved Erlang to class 1 until the admission starvation fix landed;
F941 is that fix, so Erlang is class 3 again. Red first:

```capture=docs/plan/notes/f941-admission-service/captures/f888-revert-red.log
AssertionError: 1 != 3
```

Main 419: F958 and F941 land as a pair, by Main, F958 first; the citation
of `pace-claude-quota.md` stands. Delegated: none.
