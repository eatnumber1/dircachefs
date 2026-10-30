# Making dcfs's TLC runs faster without weakening what they check

Written by: Claude Sonnet 5.5 (claude-sonnet-5-5), 2026-10-30. Read-only
research: no Bazel, TLC or Java was run, and nothing in the repository was
edited. Every number below is either read from a file or computed from numbers
read from a file; each is cited. Nothing here was measured by me, so every
effect size is an estimate, and each lever names the experiment that measures
it. Fact-checked by: deepseek/deepseek-v4-pro, read-only, 2026-10-30 (report
lane-14/.review/tlc-fact-out/report.md). Its five factual errors are fixed in
this text (the counts of targets and configs, and the rule file's path). Still
UNVERIFIED: the TLC source citations (the tlaplus source is not in the tree),
the URLs (not fetched), and the run and script numbers that are not in the tree.

Repository citations are `path:line` in the checkout at `~/Sources/dircachefs`
(main at 9738aef0). TLC source citations are the files at the pinned tag
`v1.7.4` (`MODULE.bazel:152` pins `tla2tools.jar` v1.7.4,
`third_party/tlaplus/README.md` "Pins").

The TLC source is read from the source tree under
https://github.com/tlaplus/tlaplus/tree/v1.7.4 (directory
`tlatools/org.lamport.tlatools/src`); I write them `TLC:<path>:<line>`.

## Summary: the top three levers

1. **Make the per-transition property checks cheaper (same checks, rewritten),
   starting with a profile.** All four slow `MC.tla` targets are pure safety
   runs, not liveness: every property they list is an action property
   `[][...]_vars` or an invariant, which TLC checks on every generated
   transition, including those into already-seen states
   (`TLC:tlc2/tool/ModelChecker.java:428-430`, `SpecProcessor.java:1349-1362`).
   The repo's own measurement says `ReplyObservable` alone "more than doubles"
   `large_test` (64 min with it against 27 min without,
   `formal/BUILD.bazel:268-273`). `EffectAtSyscall` and `CacheLearnsAtCommit`
   (in `small`, `nolock`, `nolock_small`) build two `Observed`/`Known` records
   per transition just to compare them
   (`formal/dcfs.tla:2434-2441,2463-2464, 2497-2499,2512-2515`); a cheap
   structural pre-guard (`dbCur' # dbCur`) is logically equivalent. Expected
   effect: possibly 1.5x to 2x on `large_test`, `nolock_test`,
   `small_coverage_test`, `interrupt_nolock_test`. Unmeasured.
2. **Give the targets that are slow at 2 workers the workers they need.**
   `small_coverage_test` (845 s), `nolock_small_coverage_test` and
   `combined_pair_test` (737 s of a 900 s guard) are in class `default` (2
   workers). The repo's only 2-worker against 4-worker pair on one model
   (`lane_rootfs_sweep_lock_test`) went 743 s to 357 s
   (`formal/BUILD.bazel:1294-1296`). This is a one-line `workers = 4` per target
   (the attribute exists, `third_party/tlaplus/tlc.bzl:159-163`). It checks the
   same thing. Expected: 845 s to about 450 to 550 s for the coverage test.
3. **Stop re-running TLC for edits that cannot change its answer, and stop
   running the same state space twice.** 6 of the 39 commits that touched
   `formal/dcfs.tla` since 2026-10-01 changed only comments or whitespace
   (script in "Lever 7"), and each such commit invalidates the cached result of
   every target that lists `dcfs.tla` in its srcs (27 mentions in
   `formal/BUILD.bazel` plus the loop-declared ones; exact count UNVERIFIED).
   Separately, `small_coverage_test` and `small_test` explore the identical
   `MC_small.cfg` (1.94 M states), and `nolock_small_coverage_test` and
   `nolock_small_test` likewise (`formal/BUILD.bazel:30-37,58-65,2215-2230`).

Liveness is not where the four slowest dcfs targets spend their time (section
1); it probably is for `combined_*` (section 1.3, UNVERIFIED).

## 1. Where the time likely goes

### 1.1 Measured times and sizes

Times are from the task brief (serial, one test at a time, 2026-10-29/30). Sizes
are the repository's own recorded counts; the count in a comment may lag the
model (the comments say "since step N").

| target | wall | class (workers) | distinct states | notes |
|---|---|---|---|---|
| `large_test` | 1173 s | largest (4) | 10,239,570 (`formal/BUILD.bazel:268`) | 65.6 M transitions (`:271`); `MC_large.cfg:39-40` lists `ReplyObservable` and `VIEW` |
| `small_coverage_test` | 845 s | default (2) | 1,942,244 for `MC_small.cfg` (`:21`) | `-coverage 1` (`:2223-2226`) |
| `nolock_test` | 579 s | largest (4) | 8,224,822 (`:285`) | |
| `interrupt_nolock_test` | 250 s | default (2) | 2,622,519 (`:144`; the comment's three counts differ by arrival rule, UNVERIFIED which is current) | |
| `combined_pair_test` | 737 s | default (2) | not recorded anywhere I found | `-lncheck final`, five temporal properties (`formal/MC_combined_pair.cfg`) |

The five sum to 3584 s, 46 % of the 2 h 9 min (7740 s) serial large tier.

Derived (my arithmetic): `large_test` is 115 us per distinct state and 17.9 us
per transition of wall time at 4 workers, about 72 us of core time per
transition if all four workers stay busy. `small_coverage_test` is 435 us per
state at 2 workers, which is 4 to 5 times `large_test`'s per-state cost and
agrees with `docs/plan/notes/time-analysis-2026-10-18.md:230-231` ("about 5x
slower per state" under `-coverage`).

History that points at the property checks (same two numbers from two files):
`time-analysis-2026-10-18.md:230-232` has `large_test` at 460 s for 7.24 M
states and `nolock_test` at 321 s for 6.04 M. Now they are 1173 s and 579 s.
States grew 1.41x and 1.36x; time grew 2.55x and 1.80x. The `BUILD.bazel`
comment attributes the step to the reply ghost and `ReplyObservable`
(`formal/BUILD.bazel:268-273`; the ghost itself added 12 % states, 9,164,576 to
10,239,570).

### 1.2 The four slow dcfs targets are safety runs

All four configs list only invariants and action properties, with `VIEW`:
`MC_large.cfg:39-40`; `MC_nolock.cfg`, `MC_small.cfg`, `MC_interrupt_nolock.cfg`
(PROPERTIES blocks: `EffectAtSyscall`, `BackingAtSyscall`,
`CacheLearnsAtCommit`, `ReplyObservable`, plus `NotRefusedUnderTheLock` or
`RefusedOnlyForAnOverlap`). Each is `[][...]_vars`
(`formal/dcfs.tla:2497,2505,2512,2581,2618`). TLC classifies a PROPERTY that is
`[]` of a subscripted action as an implied action, checked per transition; `[]P`
with P of level below 2 as an invariant; only the rest as temporal, i.e.
liveness (`TLC:tlc2/tool/impl/SpecProcessor.java:1349-1374`). So no liveness
graph is built for these four, and the `-lncheck` option does not apply to them.

What TLC does per generated successor
(`TLC:tlc2/tool/ModelChecker.java:395-440, 458`): compute the successor, test
the state constraint, compute its fingerprint (which, with a VIEW, evaluates the
VIEW expression after normalizing every value,
`TLC:tlc2/tool/TLCStateMut.java:255-267`), probe the fingerprint set, then
evaluate every implied action even for a seen state
(`ModelChecker.java:428-430`: "We need to do it even if succState is not new").
The repo's `View` builds a tuple that includes a set image
`{CrashImage(s) : s \in dbOpts}` and a per-slot function
(`formal/MC.tla:120-125`; `IdleView` at 89). Both cost per transition, not per
state; 65.6 M transitions over 10.2 M states is 6.4 transitions per state. Which
of {successor generation, VIEW, fingerprint, the four property checks} dominates
is not recorded; only the `ReplyObservable` share is (above).

### 1.3 The combined merge-gate models are probably liveness-bound (UNVERIFIED)

30 `tlc_test` targets use `mergegate_combined.tla` (15 `combined_*`, 15
`known_bug_combined_*`); all are `size=medium`, `timeout=long` (900 s), class
`default` (`formal/BUILD.bazel:2665-2913` and later). `combined_pair_test`
checks five temporal properties (`L1 L2 C1Opens C1Hands C1FixLands`) under
`FairSpec`, which conjoins a few dozen weak/strong fairness conditions,
quantified over tests, versions and merges (`mergegate_combined.tla:358-375`),
with `-lncheck final`. The model author already split the "mixed" scenario into
a safety config and a `_live` config with the comment "the liveness graph is
large" (`MC_combined_mixed_proposed_live.cfg:2`). Facts about TLC that bear on
it:

* `-lncheck final` defers liveness checking only after it has computed the
  complete state graph
  (https://github.com/tlaplus/tlaplus/blob/56d37a9b7bf529086fd961160e0b8975e224eafc/general/docs/current-tools.md#L281-L282;
  current-tools.md is not in the v1.7.4 tag; cited at master 56d37a9, as read
  2026-10-30; UNVERIFIED-for-1.7.4: the doc describes master, not our pinned
  1.7.4) but TLC still records the behavior graph while exploring, so the safety
  phase is slower too: in tlaplus issue 869 a model with liveness properties
  explored about 5 M states/min against about 15 M without
  (https://github.com/tlaplus/tlaplus/issues/869, fetched 2026-10-30; the
  maintainer's explanation is that the graph is the product of the state graph
  and the tableau).
* The liveness phase uses `min(number of checkers, workers)` threads
  (`TLC:tlc2/tool/liveness/LiveCheck.java:230`). A "checker" is one branch of
  the negated property's disjunctive normal form, so a property with one branch
  uses one thread however many workers you give TLC. This is why
  `docs/plan/notes/time-analysis-2026-10-18.md:274-275,438-440` found liveness
  at 8 workers only 2.3x faster than at 1.
* Default liveness mode (no `-lncheck`) re-checks about every 10 % growth in
  distinct states, throttled so liveness stays under a runtime ratio of 0.2
  (current-tools.md raw line 282; `TLC:tlc2/TLCGlobals.java:41-52`,
  `ModelChecker.java:666,680`). `combined_*` already uses `final`.
* `combined_pair_stalled_test` and `combined_twofixes_stalled_test` use the same
  `testonly/Combined*.tla` and the same invariants over the same reachable
  states as their non-stalled twins; only `SPECIFICATION` (`LandFairSpec`) and
  the property list differ (I compared the two cfgs:
  `/usr/bin/diff MC_combined_pair.cfg MC_combined_pair_stalled.cfg` shows only
  the spec line and the removal of `L2 C1Opens C1Hands C1FixLands`). The
  invariants are therefore checked twice over one graph.

State and edge counts and the split between exploration and "Finished checking
temporal properties" are not recorded in the repository. TLC prints both.

### 1.4 Not the problem: JVM startup, heap, GC, fingerprint-set memory

* 79 of 168 `tlc_test` targets are small (about 0.3 s each);
  `time-analysis-2026-10-18.md:211-212`. Startup is not worth tuning.
* The GC choice matches the TLC docs' advice (ParallelGC, "pauses don't matter,
  only throughput does": https://docs.tlapl.us/using:tlc:start).
* The heap cap did not slow the 547 k-state model in any of 512 m to 4 g
  (`docs/plan/notes/tlc-scaling-lowload-2026-10-18.md:37`, table rows 6-17).
  That measurement never reached the 10 M-state models (section 3, item 7).
* `-fpmem` is a fraction of the JVM's maximum heap, not of physical memory
  (`TLC:util/TLCRuntime.java:127-147` calls `Runtime.maxMemory()`;
  `FPSetConfiguration.java:70-80`), so at `-Xmx3g` the fingerprint set may use
  768 MB, 96 M fingerprints. `large_test`'s 82 MB of fingerprints fit; no
  disk-flush of the fingerprint set should occur. The doc text says "fraction of
  the memory size" (current-tools.md raw line 272), which is misleading.

## 2. Ranked levers

Legend. **Safe**: same verdict, same state set, only faster. **Trades**: changes
what is checked or how much of it. "Targets" are the repository's tlc_test
names.

### Lever 1. Profile, then make the per-transition property checks cheaper

(Safe if the rewrite is logically equivalent)

* **What.** (a) Profile one MC.tla run with the JDK's flight recorder to see
  whether next-state generation, the VIEW, fingerprinting or the property
  evaluations dominate. (b) Rewrite hot properties with cheap, logically
  equivalent pre-guards. Candidates, all in `formal/dcfs.tla`: `EffectAtSyscall`
  (2497-2499) computes `Observed(dbCur', bCur') # Observed( dbCur, bCur)` on
  every serving transition, and `Observed` builds a record with a function over
  `Names` and `ReadState` calls (2434-2441); replace the guard by
  `(dbCur' # dbCur \/ bCur' # bCur) /\ ...`, which is equivalent because equal
  arguments give equal `Observed`. `CacheLearnsAtCommit` (2512-2515) builds
  `Known(dbCur')` and `Known(dbCur)` (2463-2464); the same `dbCur' # dbCur`
  pre-guard is equivalent. `BackingAtSyscall` is already a plain comparison.
  `ReplyObservable` (2581-2587) is already guarded by
  `Serving /\ ps'[p].pc = "idle"` first; the remaining cost may be the ghost
  fields it forces into the state (`rep`, `rb`, `dcfs.tla:601-602`), or
  `ReplyWitnessed`'s set constructions on reply steps (2551-2569). (c)
  Alternative for `ReplyObservable` only: check the witness inside the replying
  actions with `Assert`, which TLC evaluates once per transition of that action,
  and drop the ghost; that changes the shape of the check and is only equivalent
  after an audit of every reply path (immediate replies flip `rb` separately,
  2573-2577), so treat it as a second step after measuring.
* **Expected effect.** Unknown; the only measured number is `ReplyObservable`'s
  roughly 2.4x (64 min against 27 min, `formal/BUILD.bazel:271-273`), which
  bounds what (c) could recover. Targets: every `MC.tla` safety config that
  lists the properties: 29 root-level configs list `ReplyObservable`
  (`grep -l ReplyObservable formal/MC*.cfg`; 36 with `formal/view_bisect/*`),
  the slow ones being `large_test`, `nolock_test`, `small_*`, `nolock_small_*`,
  `interrupt_nolock_test`, `interrupt_muts2_test`. Not the `combined_*`,
  `liveness*` or non-dcfs models.
* **Does it change what is checked?** No for (a) and (b) by construction. The
  known-bug suite (the `known_bug_*` tests expecting a specific violation) is
  the regression net for the rewrite: all must still fail with the same text.
* **Cheapest experiments.**
  1. Upper bound for the property cost. In a scratch copy, delete the
     `ReplyObservable` line (and for `MC_nolock_small.cfg` also the three other
     action properties, one run each) from the cfg and run TLC with the runner's
     flags (`third_party/tlaplus/tlc_test_runner.sh.tpl:44-48`):
     ```sh
     cd $W && /usr/bin/time -v "$JAVA" -XX:+UseParallelGC \
       -XX:ParallelGCThreads=4 -Xmx3g -Xss4m -jar "$JAR" -workers 4 \
       -cleanup -metadir $W/states -config MC_nolock_small.cfg MC
     ```
     (`$W` holds `MC.tla dcfs.tla` and the cfg; `MC_nolock_small.cfg` is 212,726
     states, `formal/BUILD.bazel:55-56`). Compare "User time" (core seconds,
     robust to load) and require the same "distinct states found" line.
  2. Where it goes. Same command with
     `-XX:StartFlightRecording=filename=$W/r.jfr,settings=profile` added before
     `-jar`, then `jfr view hot-methods $W/r.jfr` (or
     `jfr print --events jdk.ExecutionSample --stack-depth 20 $W/r.jfr`).
     Documented at
     https://docs.oracle.com/en/java/javase/21/docs/specs/man/java.html
     (`-XX:StartFlightRecording`: `filename`, `duration`, `settings=profile`)
     and https://docs.oracle.com/en/java/javase/21/docs/specs/man/jfr.html
     (`jfr print --events`, `jfr view`). The page does not list view names;
     `jfr --help view` does. That the pinned Zulu JDK 21 ships `jfr`:
     UNVERIFIED.
  3. TLC's own per-expression profile: add `-coverage 1` and read the
     expression-level counts it prints (the runner already parses only the
     action lines; `TLC:tlc2/tool/coverage/CostModelNode.java:36-95`). Note
     `-coverage` is not a clean profiler: see Lever 4.

### Lever 2. Right-size workers and classes  (Safe)

* **What.** The classes are `small` 1 worker, `default` 2, `largest` 4
  (`third_party/tlaplus/tlc.bzl:46-50`). The 4 is a CI choice ("as many as a CI
  runner has vCPUs", `tlc.bzl:39-40`); this machine has 8 cores and 62 GB
  (`nproc`, `free -g`, 2026-10-30). Candidates:
  * `small_coverage_test`, `nolock_small_coverage_test`: `default` -> 4 workers.
    `small_test`, same config, is already `largest`
    (`formal/BUILD.bazel:30-35`), so the pair is inconsistent.
  * `combined_pair_test`: 737 s of 900 s is 82 %, over the 70 % rule in
    `tlc.bzl:36-44` that moves a target to `largest`; the guard fell over under
    load. Also `interrupt_nolock_test` (250 s) and any other `combined_*` that
    measures above 630 s. Whether the combined targets gain depends on how much
    of their time is the single-branch liveness phase (section 1.3), so measure
    first.
  * `workers = 8` on this 8-core host for solo large runs. The repo's own
    scaling data: 4 to 8 workers gave 1.17x (59.8 s to 51.3 s, MC_interrupt, 547
    k states) and nothing for liveness
    (`tlc-scaling-lowload-2026-10-18.md:6-9,22-25`); 2 to 4 gave 1.5x there and
    2.08x on `lane_rootfs_sweep_lock` (743 s to 357 s,
    `formal/BUILD.bazel:1294-1296`). CPU per state also rises with workers (same
    note, conclusion 1), so more workers help wall time, not total CPU. At large
    state counts the speed-up is unmeasured
    (`time-analysis-2026-10-18.md:438-441`).
* **Expected effect.** 845 s to roughly 420-560 s for the coverage test if its
  scaling resembles the two datapoints (an estimate). Applies only where wall
  time matters; it does not reduce core-seconds.
* **Changes what is checked?** No. With a VIEW, the distinct-state count is
  independent of worker count after step 23.8b (`tlc.bzl:159-163`;
  `formal/MC.tla: 60-77`).
* **Cheapest experiment.** `bazel test //formal:small_coverage_test` before and
  after adding `workers = 4,` to that target; compare "Finished in" in
  `test.log` and require the identical coverage block and state count. (Run with
  nothing else on the host.)

### Lever 3. Do not explore the same graph twice

(Safe; costs fast-feedback or edits to configs)

* **What.** (a) `small_test` (medium tier) and `small_coverage_test` (large) run
  `MC_small.cfg` with the same invariants and properties; likewise
  `nolock_small_test` and `nolock_small_coverage_test`. In the large tier the
  medium result is normally cached, so the duplicate cost is the coverage run's
  845 s. Options: keep both (the medium one gives fast feedback); or make the
  coverage test the only run and move it into the medium tier once it is fast
  enough (Levers 2 and 4). (b) The `_stalled` combined twins re-check the
  invariants; dropping `INVARIANTS` from the stalled cfgs removes duplicate
  invariant work but not the liveness work, so the gain is small. (c) The 15
  `known_bug_combined_*` targets use the same specs as the `combined_*` ones and
  differ in one constant or the spec line; each pays a full state space for one
  violation. TLC stops at the first violation, so this is cheap when the bug is
  shallow.
* **Expected effect.** (a) up to one coverage run (845 s) if the cheaper
  coverage form is adopted; (b), (c) small.
* **Cheapest experiment.** Not applicable until a design is chosen; for (c) the
  `Finished in` line of each `known_bug_combined_*` test tells how much a
  violation run costs.

### Lever 4. Make the coverage gate cheaper

(Safe if it still checks the same list of actions; Trades if the bound shrinks)

* **What.** `-coverage N` is expression-level: every sub-expression evaluation
  bumps a `LongAdder` (`TLC:tlc2/util/statistics/CounterStatistic.java`,
  `CostModelNode.java:36-95`), and the repo measured about 5x per state
  (`time-analysis-2026-10-18.md:230-231`). The runner only needs per-action
  `distinct:generated` counts and only to know that an action with count above
  zero is still taken (`tlc_test_runner.sh.tpl:57-80`;
  `formal/coverage/MC_small.txt`). TLC 1.7.4 has no action-only coverage mode
  that I found (`TLC:tlc2/TLC.java:564-590`; options list in current-tools.md
  raw lines 232-233). Options, safest first:
  1. Lever 2 (4 workers).
  2. Run the coverage test on a smaller config in which every currently-taken
     action is still taken, so the committed report is compared with a smaller
     run. This changes the test's input, so it is a decision: it must show that
     no action drops out (compare against `formal/coverage/MC_small.txt`), and
     the full-size safety result still comes from `small_test`. Trades only if
     some rare action needs the large bound.
  3. Replace "taken" by a TLC invariant per action (`~(action ever taken)`,
     expecting a violation): each such run stops at the first hit, usually at
     small depth. That is a new test family and a spec change; not a quick fix.
* **Expected effect.** Option 2: if a config 10x smaller still takes every
  action, 845 s becomes tens of seconds. Unmeasured.
* **Cheapest experiment.** Copy `MC_small.cfg`, set `MaxMutations = 1` (or
  `Names = {"a"}`), run with `-coverage 1`, and `diff` the action list against
  `formal/coverage/MC_small.txt` (the nonzero names must be a subset of the
  smaller run's).
* **Also.** Four small tests run `-coverage 1` as "informational"
  (`formal/BUILD.bazel:1190-1192` and the three siblings at 1315, 1418, 1460).
  They are small, so the waste is small, but they pay the 5x for no gate.

### Lever 5. A symmetry reduction over request slots

(Safe if the model really is symmetric; risky; safety configs only)

* **What.** The two request slots `Procs = {"p1","p2"}` are interchangeable
  (`dcfs.tla` uses `Procs` as a slot index; `running \in Procs \cup {None}`,
  line 285; no `CHOOSE` over `Procs`, grep of `dcfs.tla`). Two ways:
  1. TLC `SYMMETRY`. Only sets of model values are permuted:
     `StringValue.permute` returns itself
     (`TLC:tlc2/value/impl/StringValue.java:228`), and the cfgs write
     `Procs = {"p1","p2"}` (strings), so the cfg must change to model values
     `{p1, p2}` and the spec must never compare them with strings. With both a
     VIEW and SYMMETRY, TLC applies the VIEW to the lexicographically smallest
     permuted state (`TLC:tlc2/tool/TLCStateMut.java:204-267`), and it does the
     permutation work per fingerprint, so per-transition cost rises. Docs:
     symmetry must be valid for the specification and every checked property,
     and "TLC does not check if a set you declare to be a symmetry set really is
     one"; "Symmetry sets should not be used when checking liveness properties"
     (https://course.khoury.northeastern.edu/cs3650/parent/tla+/toolbox/plugins/org.lamport.tla.toolbox.doc_1.5.4.201710061831/html/model/model-values.html;
     a 2017 Toolbox help page; UNVERIFIED that the current help is unchanged).
     The name set `Names` is not a candidate: `NameOrder` is a `CHOOSE` over
     orderings (`dcfs.tla:121-122`).
  2. A hand-made canonicalization in the existing `View`: sort the two slot
     states and map `running` to the canonical index. No permutation cost at
     fingerprint time, works with several workers, but it must be a congruence;
     step 23.8b's `FSnapView` bug (distinct-state count depended on worker
     count, `formal/MC.tla:64-77`) shows how that goes wrong. The
     `formal/view_bisect/` configs are the existing method for checking it.
* **Expected effect.** At most 2x on states, and states drive transitions, so at
  most about 2x time minus overhead. A real gain only for the states where both
  slots are busy and differ. Applies to `MC.tla` safety configs; not to
  `liveness*`/`interrupt_liveness*` (liveness) and not to `combined_*` (its
  roles are not interchangeable: `Tests`, `Bugs`, `Merges` are distinct).
* **Changes what is checked?** It shrinks the state set to orbit
  representatives. Sound for safety when the symmetry is real; it changes the
  distinct-state counts quoted in `BUILD.bazel` comments. The known-bug suite is
  the check that no violation disappears.
* **Cheapest experiment.** For approach 2 only: add a `View` variant that sorts
  `ps`, run `MC_nolock_small.cfg` with it and with 1 and 4 workers, require the
  same pass/fail and the same distinct-state count at both worker counts, and
  compare the count with the baseline 212,726.

### Lever 6. Liveness runs: `-lncheck final`, and the cap on liveness overhead

(Safe for passing runs)

* **What.** Only `combined_*` passes `-lncheck final`. The other
  liveness-bearing targets (`liveness_test`, `interrupt_liveness_test`,
  `interrupt_liveness_slots_test`, `reval_liveness_test`,
  `lane_rootfs_liveness_*`) use the default, which re-checks about every 10 %
  growth, throttled to a liveness runtime ratio of 0.2
  (`TLC:tlc2/TLCGlobals.java:41-52`, `ModelChecker.java:666,680`; doc text
  current-tools.md raw line 282). For a run that is expected to pass, `final`
  gives the same verdict and skips the intermediate checks, bounded by the 20 %
  throttle. For an expected violation the violation is reported at the end of
  the run instead of early, which is why you might keep the default there.
  `seqfinal` also exists in 1.7.4 and runs the liveness phase on one thread
  (`TLCGlobals.java:54-59`); do not use it.
* **Expected effect.** Up to about 20 % of liveness-bearing runs that pass;
  `interrupt_liveness_slots_test` (110,435 states, 14.5 min at load 55,
  `formal/BUILD.bazel:118-121`) is the likeliest to notice.
* **Cheapest experiment.** `tlc_args = ["-lncheck", "final"]` on
  `interrupt_liveness_slots_test`; compare "Finished in" and "Finished checking
  temporal properties in".
* **Do not.** Do not turn on `SYMMETRY` or drop `FairSpec` for liveness, and
  keep liveness configs free of `VIEW`, as `MC_small.cfg:5-6` already says.
  v1.7.4 includes the fix for liveness unsoundness with several workers (issue
  [971](https://github.com/tlaplus/tlaplus/issues/971); the release is
  https://github.com/tlaplus/tlaplus/releases/tag/v1.7.4), which is why v1.7.4
  is the right pin.

### Lever 7. Do not re-run on comment-only edits  (Safe; build-system work)

* **What.** The test action's inputs are the raw `.tla` and `.cfg` files
  (`tlc.bzl:107`), so any byte change reruns every dependent target. A genrule
  that strips TLA+ comments and normalizes whitespace, with `tlc_test` reading
  the stripped copies, would make Bazel (and the fingerprint scheme in
  `docs/plan/notes/test-regime-2026-10-29.md`) treat a comment-only edit as no
  change. Error text that quotes line numbers would change, so the stripper must
  keep line numbers (replace comments by blank lines or by equal-length
  whitespace), or tests must not rely on line numbers (the runner greps
  "Invariant X is violated", `tlc_test_runner.sh.tpl:113-122`).
* **Evidence.** My script `/tmp/tlcr/strip.py` (a TLA+ comment stripper that
  respects strings and nested `(* *)`) compares each commit's file with its
  parent, for commits since 2026-10-01: `formal/dcfs.tla` 39 commits, 6 comment-
  or whitespace-only; `formal/MC.tla` 14 commits, 2. That is 15 % of `dcfs.tla`
  commits, each of which re-runs every target depending on `dcfs.tla`, the large
  ones included (about an hour of TLC at the serial large-tier times). The
  stripper is crude (no handling of `\*` inside a string with escapes beyond
  `\"`), so treat 6 as a floor-ish estimate.
* **Changes what is checked?** No.
* **Cheapest experiment.** Run `/tmp/tlcr/strip.py` over a longer window, or
  hand-review the 6 commits.

### Lever 8. JVM and TLC runtime knobs for the large class

(Safe; probably small at 4 workers)

* **Heap.** `largest` is `-Xmx3g` (`tlc.bzl:49`). The only evidence that a small
  heap is free is on models of 65 k to 547 k states
  (`tlc-scaling-lowload-2026-10-18.md:36-37`) and on lane-5's 10-07 runs of
  `large_test`/`nolock_test` at 2660 MB, which passed
  (`time-analysis-2026-10-18.md:290-293`); neither measured GC time on the
  current 10 M-state `large_test`. Experiment: run `large_test`'s command with
  `-Xlog:gc:file=$W/gc.log` at `-Xmx3g` and `-Xmx6g`, sum the pause times
  (`-Xlog:gc` is a JDK 21 unified-logging flag; I could not read its entry in
  the Oracle page I fetched, the page was truncated before that section), and
  compare wall time. The host has 62 GB. If GC is a few percent, drop this.
* **`-checkpoint 0`.** TLC checkpoints every 30 minutes by default and a
  checkpoint stops all workers (`TLC:tlc2/TLCGlobals.java:123-163`; option text:
  current-tools.md raw lines 220-221); `0` disables (`TLCGlobals.java:153-155`).
  The tests never recover from a checkpoint (`-cleanup`). `large_test` alone is
  19.5 min, so only runs that stretch past 30 min under load pay. Safe and tiny;
  free to add in `tlc_test_runner.sh.tpl`.
* **Off-heap fingerprint set and the queue prototype.**
  `-Dtlc2.tool.fp.FPSet.impl=tlc2.tool.fp.OffHeapDiskFPSet` and
  `-Dtlc2.tool.ModelChecker.BAQueue=true` are documented for "many-core
  performance"
  (https://github.com/tlaplus/tlaplus/blob/56d37a9b7bf529086fd961160e0b8975e224eafc/general/docs/current-tools.md#L328-L331;
  master 56d37a9; UNVERIFIED-for-1.7.4); the off-heap set also uses all of
  `-XX:MaxDirectMemorySize` (`TLC:tlc2/tool/fp/FPSetConfiguration.java: 82-90`)
  and does not support checkpoints
  (`OffHeapDiskFPSet extends NonCheckpointableDiskFPSet`). Issue 869 reports
  `BAQueue` + `OffHeapDiskFPSet` slowing one model from about 23 M to 14 M
  states/min (the figures are from issue 869's benchmark table), and the
  maintainer notes the benchmark infrastructure was lost
  (https://github.com/tlaplus/tlaplus/issues/869). At 4 workers on 10 M states I
  expect no gain; test only if Lever 2 puts 8 workers on one run. Experiment:
  add each `-D` before `-jar` on `MC_nolock_small.cfg` at 8 workers; compare
  wall and "User time".
* **Trade: fingerprint polynomial `-fp`.** Not a speed lever (current-tools.md
  raw lines 265-266).

### Lever 9. A newer TLC  (Safe in intent; unverified in effect)

The pinned 1.7.4 is from 05 Aug (the year is UNVERIFIED: the releases page shows
only "05 Aug"), the "latest stable"; the next release, 1.8.0, is a rolling
pre-release whose asset is replaced in place, so it cannot be pinned by hash
(`third_party/tlaplus/README.md` "Pins";
https://github.com/tlaplus/tlaplus/releases lists no performance item for it).
The master branch has performance-flavoured commits since 1.7.4, from
`GET /repos/tlaplus/tlaplus/commits?since=2024-08-06` (UNVERIFIED: 600 commits
read, 2026-10-30): `Simplify integer arithmetic with faster Math.multiplyHigh`
(4bdabbea3a, 2025-02-09, the fingerprint arithmetic),
`implement constant context TLCCache` (3b11554982, 2025-07-22),
`Disable invasive DiskStateQueue tracing for performance` (bb34f11df2,
2026-09-21),
`Cache the value of a LazyValue together with the states it holds for`
(0288333a5e, 2026-10-17, a race fix),
`Measure what lazy normalization saves under symmetry reduction` (5362d19c92,
2026-10-12), `Run performance tests with OffHeapDiskFPSet` (7f9aaada,
2025-01-26). Each is at `https://github.com/tlaplus/tlaplus/commit/<sha>`. I do
not know their magnitudes. Experiment: download the rolling jar into a scratch
directory, run `MC_nolock_small.cfg` at 4 workers on both jars, compare wall,
"User time" and the distinct-state count. Using it in CI needs a pin; if the
gain is under about 20 % it is not worth the unpinned asset.

### What trades completeness (not recommended; listed for completeness)

* `-simulate` (random behaviors, no state graph, no completeness;
  current-tools.md raw lines 302-304) and `-depth` (the simulation depth,
  default 100; raw lines 241-242): they find bugs, they do not prove their
  absence. Not a replacement for a pass-must-mean-exhaustive test.
* `-dfid N` (depth-first iterative deepening, current-tools.md raw lines
  244-245): in 1.7.4 it asserts one worker and no liveness checking
  (`TLC:tlc2/tool/DFIDModelChecker.java:63-66`). It is slower on wide spaces and
  not parallel. Not useful here.
* State or action `CONSTRAINT`s and smaller bounds (`MaxMutations`,
  `MaxCrashes`, `Names`, `Procs`): these shrink the model and so change what is
  proved. The repo already does this where it is justified and documented
  (`NoCacheDurable`, `formal/MC.tla:106-118`). Any further cut needs the same
  argument.
* 64-bit fingerprints already mean a nonzero chance of missing a state. My
  estimate for `large_test`: with n = 1.02e7 distinct states, the chance of any
  collision is below n^2 / 2^65 = 2.8e-6 (a birthday bound; TLC's fingerprint is
  a 64-bit polynomial fingerprint, `TLC:tlc2/util/FP64.java`). Nothing to trade
  away; switching `-fp` per run changes nothing material.
* **Apalache** (https://apalache-mc.org/docs/): symbolic and SMT-based
  (UNVERIFIED). It checks executions of bounded length (`check --length=N`,
  default 10, "an incomplete technique") and inductive invariants (three runs:
  `IndInit`, `IndNext`, `IndProp`), and lists a `--temporal` option whose
  behavior the running page does not describe
  (https://apalache-mc.org/docs/apalache/running.html). It needs type
  annotations on all variables and constants (UNVERIFIED), and its known issues
  include non-constant integer ranges and unbounded `Seq(S)`
  (https://apalache-mc.org/docs/apalache/known-issues.html). In our spec,
  `dcfs.tla` uses `1..NumNames` and `2..Len(bSeq)` with non-constant bounds
  (`dcfs.tla:121` and `dcfs.tla:432-433`), `RECURSIVE Choices` (`dcfs.tla:433`)
  and string building (`"o" \o ToString(i)`, `dcfs.tla:126`), so a port is a
  rewrite. A bounded run proves less than TLC's exhaustive one; an inductive
  invariant proof can prove more, but needs a hand-written inductive
  strengthening. Not a speed-up of the current checks; a different, additional
  assurance for a small piece such as `mergegate_combined.tla`, if someone wants
  it.

## 3. What looks wrong or wasteful in the current setup

1. **`combined_pair_test` is mis-classed.** 737 s solo against a 900 s guard is
   82 %; `tlc.bzl:36-44` sends a target above 70 % of its timeout to `largest`.
   The test is also a load-sensitive verdict (timeout under 30-way load), which
   the load-agnostic rule (`docs/rules/style/load-agnostic-tests.md`) says tests
   must not be; the size/timeout is `medium`/`long`
   (`formal/BUILD.bazel:2665-2673`). Moving it to `largest` and to `eternal` (as
   `large_test` is) fixes both. The other 29 other `combined_*` targets share
   the same size/timeout/class; their solo times are not in the brief, so some
   may be close behind. UNVERIFIED.
2. **Inconsistent workers on the same config.** `small_test` (largest, 4)
   against `small_coverage_test` (default, 2), same config, and the one with 5x
   per-state overhead gets half the workers
   (`formal/BUILD.bazel:30-35, 2215-2220`).
3. **Duplicate exploration** of `MC_small` and `MC_nolock_small` (Lever 3) and
   of the `combined_*` invariants across the `_stalled` twins.
4. **Large-class workers are set by CI, not by this host.** `largest` is 4
   workers because a CI runner has 4 vCPUs (`tlc.bzl:39-40`); on this 8-core
   host a serial run leaves half the cores idle. In a parallel run the cpu tag
   does the accounting, so this only matters when the tier runs serially (the 2
   h 9 min case).
5. **Per-transition cost is paid by every config that lists a heavy property**
   (section 1.2, Lever 1). `EffectAtSyscall` and `CacheLearnsAtCommit` compute
   `Observed`/`Known` of two states on every transition when a structural
   `dbCur' # dbCur` test would do.
6. **`-coverage` as "informational"** in four small tests
   (`formal/BUILD.bazel: 1190-1192,1315,1418,1460`): they pay a 5x and no gate
   reads it.
7. **The `-Xmx` justification does not cover the biggest models.** The note that
   blessed 512 m to 4 g measured MC_interrupt (547 k states) and a 65 k-state
   liveness run (`tlc-scaling-lowload-2026-10-18.md:3-25`), and `tlc.bzl:23-31`
   extrapolates; `large_test` is 10 M states and has not been timed against
   other heaps. Likely fine (`-fpmem` is a fraction of the heap, section 1.4),
   but not shown.
8. **`-lncheck final` is on only for `combined_*`**; the other liveness-bearing
   targets pay the periodic liveness checks (Lever 6).
9. **Default 30-minute checkpoints are active** and useless in a test that
   starts with `-cleanup` (Lever 8).
10. **Liveness graph parallelism is capped by the number of property branches**
    (`LiveCheck.java:230`), so `-workers` above that number gives the liveness
    phase nothing, and the `default` class's 2 workers may already cover it.
    `combined_*` has several properties; how many branches TLC makes is in the
    log line "Checking temporal properties ... (N branches of ...)"
    (`LiveCheck.java:197-200`). UNVERIFIED.

## 4. Open questions (all UNVERIFIED)

1. How the 1173 s of `large_test` splits among successor generation, VIEW
   evaluation, fingerprinting, the fingerprint set and `ReplyObservable`. Lever
   1's experiments answer it.
2. State counts, edge counts, number of liveness branches and the safety/
   liveness time split of `combined_pair_test` and the other 28 `combined_*`
   targets (all in TLC's log; not in the repository).
3. Whether `EffectAtSyscall`/`CacheLearnsAtCommit` really dominate `small`,
   `nolock` and `nolock_small`. The 64-against-27-minute figure is for
   `ReplyObservable` in `MC_large.cfg`, which lists no other property.
4. Whether the current distinct-state counts in the `BUILD.bazel` comments are
   still accurate (several say "since step N").
5. Whether worker scaling at 10 M states is better than the 4-to-8-worker 1.17x
   seen at 547 k states (`time-analysis-2026-10-18.md:438-441` records it as
   unmeasured).
6. The effect on a 10 M-state run of `-Xmx3g` versus larger heaps (GC time).
7. Whether `OffHeapDiskFPSet`/`BAQueue` help at 8 workers on our spec, given
   issue 869's slowdown report.
8. Whether TLC master is faster than 1.7.4 on our models, and by how much.
9. Whether `jfr` and JFR recording are present in the pinned Azul Zulu 21 remote
   JDK (`MODULE.bazel`, `@remotejdk21_linux`).
10. Whether the `current-tools.md` on master matches the 1.7.4 behavior for
    every option cited from it. For `-lncheck`, `-checkpoint`, `-coverage` and
    `-dfid` I checked 1.7.4's `TLC.java` parses them (lines 515-524, 564-590,
    590-600, 768-790); for `OffHeapDiskFPSet` and `BAQueue` I checked that the
    1.7.4 sources contain them (`OffHeapDiskFPSet.java`,
    `ModelChecker.java:982`). The 1.7.4 tag has no copy of the doc file.
11. Whether `Procs` is symmetric in every sense TLC needs. The slots look
    interchangeable by reading `dcfs.tla`; I did not audit every use, and
    `Trace.tla`/trace validation reads slot state too.
12. Whether a comment-stripping genrule is acceptable to the rule that says the
    fingerprint is Bazel's action key (`test-regime-2026-10-29.md`,
    "Fingerprint"). It is compatible in principle; I did not check the verifier
    tool.

## Sources

Repository (path:line, checkout at 9738aef0): `third_party/tlaplus/tlc.bzl`,
`third_party/tlaplus/tlc_test_runner.sh.tpl`, `third_party/tlaplus/README.md`,
`MODULE.bazel`, `formal/BUILD.bazel`, `formal/tlc_classes.bzl`, `formal/MC.tla`,
`formal/dcfs.tla`, `formal/MC_*.cfg`, `formal/mergegate_combined.tla`,
`formal/testonly/CombinedPair.tla`, `formal/coverage/MC_small.txt`,
`docs/plan/notes/time-analysis-2026-10-18.md`,
`docs/plan/notes/tlc-scaling-lowload-2026-10-18.md`,
`docs/plan/notes/test-regime-2026-10-29.md`.

External (fetched 2026-10-30):
* TLC options and Java properties:
  https://github.com/tlaplus/tlaplus/blob/master/general/docs/current-tools.md
  (I read the raw file at
  `https://raw.githubusercontent.com/tlaplus/tlaplus/master/general/docs/current-tools.md`;
  line numbers in this note are that file's).
* TLC source at tag v1.7.4:
  `https://github.com/tlaplus/tlaplus/tree/v1.7.4/tlatools/org.lamport.tlatools/src`.
* TLC v1.7.4 release notes:
  https://github.com/tlaplus/tlaplus/releases/tag/v1.7.4
* GC advice and options: https://docs.tlapl.us/using:tlc:start
* `-lncheck final` and liveness overhead:
  https://github.com/tlaplus/tlaplus/issues/869
* Symmetry rules: the Toolbox "Model Values and Symmetry" help page (URL in
  Lever 5).
* JDK flight recorder:
  https://docs.oracle.com/en/java/javase/21/docs/specs/man/java.html and
  https://docs.oracle.com/en/java/javase/21/docs/specs/man/jfr.html
* Apalache: https://apalache-mc.org/docs/,
  https://apalache-mc.org/docs/apalache/running.html,
  https://apalache-mc.org/docs/apalache/known-issues.html
* Post-1.7.4 TLC commits: GitHub commits API listing for tlaplus/tlaplus since
  2024-08-06.
