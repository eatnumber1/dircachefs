# Which formal models to combine (F1033)

Researched by: max/claude-opus-5-5
Fact-checked by: agy/gemini-4-hydrogen-medium (2026-11-17): MERGE, no findings

Written 2026-11-17 in lane-26 on branch `formal-composition-sweep`, from
main at 33543238c. Row: `docs/plan/followups/F1033.tsv`. No model is
changed here.

## The question

russ, 2026-11-17: "a sweep of all of our formal models and figure out if
there's any that we should be combining (per the 'soundness of parts does
not imply soundness of the whole') axiom".

Two models are a candidate when the parts they model run in one system and
interact through shared state, ordering or failure, but are checked apart:
then each can hold and the composition fail. The failure has four shapes,
used as labels below: **interleaving** (steps of one part between steps of
the other), **failure** (one part's failure seen by the other), **resource**
(both assume a resource is theirs) and **environment** (one model's
environment assumption is something the other part does not guarantee).

How to read the evidence. Repository claims cite `path:symbol`. "Read" means
I read the cited text; "inferred" marks a conclusion I drew and did not
check by running anything. Machine-local files (the coordinators' drain logs
under `~/.cache/dcfs/`, the local `~/.config/dcfs/pools.toml`) are not
tracked; I cite them by path, with their figures in prose, where I use
them, read 2026-11-17.

## Summary

The dcfs protocol models are composed where it counts (one `EXTENDS` chain,
and `spinup.tla` over `MC`), and the separate dcfs-side models state their
boundaries with `dcfs.tla` explicitly; their shared assumption to watch is
one request at a time, which today's single-threaded loop makes true. The
gap is on the tooling side, in admission: production's one refusal
predicate is the conjunction of terms that five models check one at a
time, each with the others at zero, two of its terms (pacing and the outage
ceiling) are in no model, and every consumer of admission (the inbox, the
foreman lifecycle, the liveness scan) assumes a guarantee admission does
not give. Starvations of coordinators are the evidence. Erlang's on
2026-11-13 (`docs/plan/followups/F888.tsv`: the burn budget, since removed
by F941) ended with a hand move to class 1. On 2026-11-16/17 Lamport
waited about 21 h, refused by the unmodelled pace term while the inbox
and the liveness scan assumed admission would let it run (2.2), and Erlang
waited about 18 h, refused at ceilings where the reserved points
(`Ledger.reserved`: running turns' reservations and completed charges not
yet released; the log does not split them) and the outage path's fixed
ceiling compose (2.1). No single model could have shown either.

Ranked list (risk of a real composition bug times cost to check; details in
"Candidates"):

1. **Admission's refusal terms together, over coordinator turns.**
   Combine (one new small model). Evidence: the local `pools.toml` note
   (the held charges of finished turns refusing at the ceiling), the
   outage ceiling of 100 against the target of 115, and Erlang's ceiling
   refusals on the reserved points (`Ledger.reserved`: running turns'
   reservations and completed charges not yet released; the log does not
   split them); pacing is in no model.
2. **Admission's guarantee to its consumers** (`foreman_inbox.tla`,
   `foreman.tla`, `liveness_scan.py`). Assume-guarantee contract, checked
   in the model of 1. Evidence: Lamport's 21 h, refused on pacing and
   reported by nothing.
3. **The outage exemption against the guarantees of the chain holds and of
   planning.** Combine, inside F1030's model (model first).
4. **A failed durable point under `dcfs.tla`.** Already step 25.28d's
   model half; no new combination.
5. **Interrupts, file requests and a crash in one dcfs configuration.**
   Add a configuration; no new spec.
6. **Several lands at once against the Bazel gate's order.** Extend
   `gate_order.tla`'s one land to a set (interface check).
7. **One request at a time** in `durability.tla`, `reval.tla`,
   `lifetime.tla` and `ident.tla` against `dcfs.tla`'s interleaving.
   Assume-guarantee, triggered by the coroutine step.
8. **The allocator's lock** changed under its model (F998). Re-check the
   model's atomicity premise.

Everything else: leave separate (reasons in "Left separate").

## 1. Inventory

All 80 `.tla` files at the top of `formal/`. The subdirectories hold
variants, not systems: `known_bugs/` (154 `.tla`), `limitations/` (6) and
`testonly/` (15) each `EXTENDS` a top-level module (`MC`, `MCident`,
`MCgate`, `mergegate_combined`, `MClifetime`, `MCreval`, `atime_matrix`,
`spinup`, `instance`, `durability`, ...), so they are covered by their
base's row. No module uses `INSTANCE`: every composition in `formal/` is an
`EXTENDS` chain (read: a grep of `INSTANCE` finds only
`formal/spec_check/testdata/`).

Shared resources, abbreviated in the table: **B** the backing filesystem;
**DB** the cache database and its dirty set; **K** the kernel (FUSE request
stream, its inodes, nodeids and caches); **Q** the quota pools' meters and
the admission reservation ledger; **G** the Bazel gate's slots and
admission lock; **M** main and the merge gate's red record; **L** a lane
checkout and its sandbox; **I** a coordinator's inbox and session locks;
**H** the guest/host trace channel.

### The dcfs protocol and its neighbours

| Module | Models; stands for | State variables | Shares | Composition |
|---|---|---|---|---|
| `dcfs_base` | constants, variables, cache reader of the write-through protocol; `dcfs/backing.cc`, `dcfs/metadata_cache.cc`, `dcfs/dir_cache_fs.cc` | `bCur bSeq dbCur dbOpts mode seq inflight eseq durableD running ps servedWrong fm stamp muts crashes ge` | B DB K | head of the chain |
| `dcfs_ns_reads` | readdir, readdirplus, getattr of D | (base's) | B DB K | `EXTENDS dcfs_base` |
| `dcfs_phase1` | mutations' phase 1 | (base's) | DB | `EXTENDS dcfs_ns_reads` |
| `dcfs_ns_mutations` | create, setattr of D, unlink, rmdir, rename | (base's) | B DB | `EXTENDS dcfs_phase1` |
| `dcfs_sync` | sync point, fsync, write | (base's) | B DB | `EXTENDS dcfs_ns_mutations` |
| `dcfs_interrupt` | FUSE_INTERRUPT | (base's) | K | `EXTENDS dcfs_sync` |
| `dcfs_atime` | access times of F | (base's) | B DB K | `EXTENDS dcfs_interrupt` |
| `dcfs_borndirty` | born-dirty create | (base's) | DB | `EXTENDS dcfs_atime` |
| `dcfs_steps` | arrival, crashes, recovery, `Init`, `Next` | (base's) | all | `EXTENDS dcfs_borndirty` |
| `dcfs` | the properties | (base's) | | `EXTENDS dcfs_steps` |
| `MC` | configuration root of every dcfs cfg | | | `EXTENDS dcfs` |
| `MCview`, `MClitmus`, `InterruptReach` | VIEW bisection; Ferrite-style crash litmus; interrupt reach witnesses | (MC's) | | `EXTENDS MC` |
| `spinup` | the backing disk's spin-ups under the whole protocol | MC's plus `dev spinups causes kc kdirty fresh owed postReads lossSeen` | B K + disk | `EXTENDS MC`: a product, already composed |
| `Trace` | trace spec of `dcfs` | `l okey` | | `EXTENDS dcfs` |
| `atime_matrix` | access-time designs against mount options; one object X | `fine env seen now ba bd kd fresh cfresh ic held pt ca mk pd dca dmk dpd mut mutDone crashed dev waits fs nspins xspins odd clk remounted` | B K DB (one row) | separate; abstracts the protocol to X's row (`formal/README.md:the-access-time-matrix`) |
| `durability` | how old a commit a power loss takes; `DirCacheFS::MaybeSyncNow`, `FinishSyncPoint`, `MakeCacheDurable` | `since oldest dirty busy due failed owed ended fsynced` | DB | separate check of the system `dcfs` models |
| `instance` | lock release at a daemon's death, the umount helper (step 12.30) | `pc held lfLinked dev mounted link hpc hdb hHolder hBefore` | DB (instance lock), K (`/dev/fuse`) | separate; refines `dcfs`'s one-step `Crash` |
| `reval` | reuse across a backing change (descriptors, cached mode, casefold) | `bF cF kAttr sfd wfd hs lastOpen writeErr bD cD changes` | B K DB | separate; "shares no module and no state" (`formal/README.md:the-revalidation-model`) |
| `MCreval`, `RevalTrace` | config root; trace spec | `l` | | `EXTENDS reval` |
| `lifetime` | nodeids, lookup counts, rows, removed records, held descriptors | `st obj nextId stub stubHigh bName bState pend run clean crashes cut queued forgetErr` | K DB B | separate (`formal/README.md:the-lifetime-model`) |
| `MClifetime`, `LifetimeTrace` | config root; trace spec | | | `EXTENDS lifetime` |
| `ident` | what a nodeid and generation stand for; NFS handles; recycling, power loss, wipe | `bName bState rows nextId stubHigh dirty dur rec kin nfs mints probe run clean crashes powers wipes badMade sid dbSid srv hep swaps outages rootBt dbRootBt dbRootOf cmpSplit` | K DB B | separate (`formal/README.md:the-identity-model`) |
| `MCident`, `IdentTrace` | config root; trace spec | | | `EXTENDS ident` |

### The tooling: admission

| Module | Models; stands for | State variables | Shares | Composition |
|---|---|---|---|---|
| `admission` | the rule of `tools/agents/admission.py`: a free slot and a pool below its ceiling, the ceiling a bit (`full`) | `state full running startedFull` | Q | separate; the registry's model of admission (`tools/repo_shape_models.txt`, row `admission`) |
| `admission_reservation_ledger` | the ledger transaction: meter plus held charges plus the envelope under the ceiling; resets; unknown cost; `admission_reservations.transaction` | `now meter actual held charged completed events unbounded unread` | Q | separate |
| `admission_meter_coverage` | release of a completed charge after a measured lag (F949) | `now charged completed held meter relaunched` | Q | separate |
| `admission_reservation_release` | coordinators' own turns through admission, release after the lag, paused coordinators, liveness (F983) | `phase done spent meter held ended aged` | Q I | separate |
| `admission_service` | online single-pool dispatch with durations, classes, exempt jobs | `now starts finishes active remaining reserved dispatchDelay` | Q | separate |
| `MC_admission_service`, `MC_admission_persistent` | config roots | | | `EXTENDS admission_service` |
| `admission_pool_service` | cross-pool dependency litmus (worker pool claim carried to a coordinator turn) | `now starts routes finishes active spent missed` | Q | separate |
| `admission_placement` | horizon-optimal placement oracle (F892) | `now starts routes dispatchedClass plans ideal bestPlan bestIntent` | Q | separate |
| `admission_quota_reference` | P1 conservation / P2 order oracle (Main 370) | `now starts routes plan dispatchedPriority` | Q | head of a chain |
| `admission_dependency_reference` | dependency-derived funding, joint supply | (base's) | Q | `EXTENDS admission_quota_reference` |
| `admission_pick_loss` | the pick by loss (F965) | (base's) | Q | `EXTENDS admission_quota_reference` |
| `admission_chain_reference` | coordinator chains' holds per level and seat moves | `seat used moves reserved breaches fresh` | Q | separate |
| `admission_quota_planning` | planning holds for blocked preferred work, wakes, idle-pool event (F971) | `t used b launchedL wrongRefusal woken wokeAt open screen told toldAt tells rRunning` | Q I | separate |
| `MC_admission_{chain_reference,dependency_reference,pick_loss,placement,pool_service,quota_reference,reservation_ledger}` | config roots | | | `EXTENDS` their module |

### The tooling: coordinators, gates, lands, lanes

| Module | Models; stands for | State variables | Shares | Composition |
|---|---|---|---|---|
| `foreman` | run lifecycle: admit, hold, start, stop, children, notices (`foreman.py`) | `x` (a record) | L Q I M | separate |
| `MCforeman`, `ForemanTrace`, `MCforemanTrace`, `MCforemanJournal`, `MCforemanJournalRefused` | config root; trace spec and replays (`ForemanJournal` is generated by `formal/BUILD.bazel`) | `l` | | `EXTENDS foreman` |
| `foreman_inbox` | a coordinator's message path: send, drain, turn lock, defer on admission (`foreman_session.py`) | `inbox mark got counter seqHold spc sidx spick dpc batch tags ai live closed timer orphans stray rechecks retries deferred woken defers sendHold wakeHold drainHold crashes published returned prior named` | I Q | separate |
| `MCforemanInbox`, `ForemanInboxTrace`, `MCforemanInboxTrace` | config root; trace spec | | | `EXTENDS foreman_inbox` |
| `liveness_scan` | the scan's dedup under its ledger lock (`liveness_scan.py`) | `world lockHolder pc seen count reported obs lockWorld obs1 obs2 diffSince lastRep bad steps` | I | separate |
| `gate` | the Bazel gate: weighted flocks (`bazel_gate.py`) | `pc refs adm sc cl sg` | G | separate |
| `MCgate`, `gate_stream`, `GateTrace` | config root; a stream of light gates; trace spec | | | `EXTENDS gate` / `MCgate` |
| `gate_order` | who passes the queue in front of admission; lands first (`gate_queue.py`) | `st nlq cont adm held arrived late` | G | separate; units by count, "`gate.tla` models the flocks" |
| `MCgate_order` | config root | | | `EXTENDS gate_order` |
| `land_hold` | a land regates once when main moved (F549, `land.py`) | `main moves pc base gatedOn mergedOn passes reason` | M | separate |
| `land_lock` | lands queue for main (F587) | `main moves landMerges deaths fails pc ticket next pick base baseMerges gatedOn raced killed mergedOn waited wake hist` | M G | separate |
| `MCland_hold`, `MCland_lock` | config roots | | | `EXTENDS` |
| `mergegate` | the red-record rule of `merge_lane.py` | `red fixer landed bad` | M | head |
| `mergegate_owned` | owned-red group landing | (base's) | M | `EXTENDS mergegate` |
| `MCmergegate`, `MergeTrace` | config root; trace spec | | | `EXTENDS mergegate` |
| `mergegate_combined` | every merge gate rule, the ledger, the verifier, CI and the culprit pipeline in one model | `main live tr res ranPass ev bad pile worse prep sub esc rem breach ivr stalled preempts flakes susp ci passPos cp redRec` | M | the precedent combination (`formal/README.md:the-combined-merge-gate-model`) |
| `lane_containment` | the lane sandbox (`lane_sandbox.cc`), its binds, PID namespace, the gate slots bind | `mnt pst sess io chk fm ops rv jb last` | L G | separate |
| `LaneContainmentTrace` | trace spec | `l` | | `EXTENDS lane_containment` |
| `allocator` | F-number allocation against clerk drains (`dashboard_lanes.py`) | `queued unrelated lastBrief inflight rows history readStatus issued unsafeReadReturn` | M (followups rows) | separate |
| `flight_recorder` | the guest trace capture channel (design, no code yet) | `setup guest traceOn emitted ring console helloSent statsSent dropped lostSet hangMark diedHung offNormal hostfile hostSetup hostStats verdict` | H | separate |
| `MCliveness_scan` | config root | | | `EXTENDS liveness_scan` |

So every group is either one `EXTENDS` chain (dcfs, `admission_quota_reference`
and its two extensions, `mergegate` and `mergegate_owned`, `gate` and
`gate_stream`) or a separate check of one system. The separate checks of one
system are: the dcfs side (`dcfs`, `durability`, `instance`, `reval`,
`lifetime`, `ident`, `atime_matrix`); admission (eleven modules); the
coordinator side (`foreman`, `foreman_inbox`, `liveness_scan`); the gate
(`gate`, `gate_order`); and main (`land_hold`, `land_lock`, `mergegate`,
`mergegate_combined`, `allocator`).

## 2. Candidates

### 2.1 Admission's refusal terms, over coordinator turns (combine)

**The interaction.** Production decides a turn with one predicate.
`tools/agents/admission.py:reserved_decision` reconciles the ledger, then
for each pool calls `admit`, whose ordinary path is `concurrency_refusal`,
`screen_refusal`, `budget_refusal` (meter plus the ledger's reserved points
plus the job's bound against `pool_target`), `pace_refusal` (the same draw
against the pace line) and `priority_refusal` (planning's displacement), and
then `_headroom_decision` (meter plus the ledger's reserved points plus the
chain holds of `_chain_holds` against the ceiling). The outage path of
`admit` and `_headroom_decision` replaces the ceiling with `OUTAGE_CEILING`
(100), drops pacing and displacement and the chain holds, and keeps the
others' reservations (read).

Each term is in its own model, with the others at zero (read):

| Term | Model | What the model leaves out |
|---|---|---|
| ceiling, as a bit | `formal/admission.tla:NothingStartsAtCeiling` | everything but the bit |
| held charges of completed turns, release after the lag | `formal/admission_reservation_release.tla:Reserve` (`Counted + Cost <= Ceiling`) | chain holds, planning holds, pacing, any exemption; one ceiling |
| charges, resets, unknown cost | `formal/admission_reservation_ledger.tla` | release before reset; liveness |
| chain holds | `formal/admission_chain_reference.tla:ReservationsFit` | the ledger's held charges of finished turns; several chains (F959) |
| planning's held room | `formal/admission_quota_planning.tla:Held` in `LaunchL` | the ledger, chain holds, pacing |
| exempt jobs | `formal/admission_service.tla:Exempt` (charged in full) | the outage path's different ceiling |
| pacing (`pace_refusal`) | none | |
| the outage ceiling (`OUTAGE_CEILING`) | none | |
| a pool target above 100 | none: every model's ceiling is one constant | |

**The evidence, and what it shows.** Two starvations of 2026-11-16/17,
of different causes.

*Lamport: the pace term, not a composition.* The F1029 row
(`docs/plan/followups/F1029.tsv`) records that admission refused Lamport's
turn at 00:36 PST on 2026-11-17, deferred since about 03:20 PST on
2026-11-16, for pacing: the Claude week at 85.0% plus 3.42 reserved and
3.46 job points against a pace line of 56.9%. F1030
(`docs/plan/followups/F1030.tsv`) gives the wait as about 21 h. Lamport's
drain log, `~/.cache/dcfs/foreman-11.session.json.drain.log` (a foreman
session log, kept out of the repository; its lines carry no time), ends
with refusals of the same kind, the last one 86.0% plus 10.41 reserved
and a bound of 0.00 against a pace line of 57.8%.

`pace_refusal` refuses when the meter plus the reserved points plus the
bound pass the line (`tools/agents/admission.py:pace_refusal`, read). In
both refusals the meter alone (85.0, 86.0) is already past the line (56.9,
57.8), so the holds decided nothing: pacing refused on the meter. Lamport's
starvation is the unmodelled pace term together with the consumers'
premise of 2.2, not several terms composing.

*The holds and the ceiling: where terms do compose.* Main (2026-11-17;
the local file records no exact time) raised the local Claude week target
from 100 to 115. Its comment in `~/.config/dcfs/pools.toml` (local,
untracked; read 2026-11-17, and since removed, when Main set the target to
99 after russ's reset token) gave the reason: at a target of 100 the
reservations of finished turns, held until the meter covers them (F983),
counted 86% used plus about 14 reserved, 99.98, and refused every Claude
job while the meter read 86%. That is the ceiling refusing with the meter
below it, on the held charges of turns that had finished: two terms, two
models (`admission_reservation_release.tla` holds them, `admission.tla`
has the ceiling as a bit). While the target was 115, on 2026-11-17, the
ordinary ceiling was `pool_target` of that target
(`tools/agents/admission.py:pool_target`: the target less a reserve
scaled by the time left, or `ramp_target` in the last `ramp_hours`), while
the outage path's ceiling was `OUTAGE_CEILING`, 100. With the local
reserve at 0, `pool_target` was 115 outside the ramp; in the last 24 h
before the Friday reset it would have been the seed's `ramp_target`, 99
(`tools/agents/config/pools.toml`, inherited by
`tools/agents/admission.py:seed_ramps`). So on 2026-11-17 an outage turn
faced 100 where an ordinary turn faced 115.

*Erlang.* Its turn log, `~/.cache/dcfs/foreman-20.session.json.turns.jsonl`
(a foreman session log, kept out of the repository), has a record at
2026-11-16 10:14:52 PST and none after it until 2026-11-17 04:26:04 PST,
about 18 h (my scan of its `timestamp` fields for gaps over 3 h). Its
`.deferred` file was gone when I read it, the deferral having ended, so I
could not read when it began. Its drain log,
`~/.cache/dcfs/foreman-20.session.json.drain.log` (no times; last written
04:25:50 PST on 2026-11-17), ends with ceiling refusals, alternating
between a ceiling of 100.0% and one of 115.0%: 86.0% plus 13.98 reserved
and 3.52 job points against 100.0%; 86.0% plus 28.03 reserved and 3.51
against 115.0%, then the same against 100.0%; 87.0% plus 24.55 reserved
and 3.56 against 100.0%, then the same against 115.0%.

The reserved points are `Ledger.reserved`
(`tools/agents/admission_reservations.py:Ledger`, method `reserved`, read):
the sum of every reservation but the asking job's, so running turns'
reservations and completed charges not yet released alike; the log does
not split them. In each refusal the meter (86, 87) is under the ceiling
and the sum passes it only with the reserved points: 86 + 13.98 + 3.52 >
100, and 86 + 28.03 + 3.51 > 115. These are the reserved points and the
ceiling composing. The message is `budget_refusal`'s for both paths, so a line
does not name its path; that the lines at 100.0% after a line at 115.0%
are outage turns is inferred from the ceilings' values (only
`OUTAGE_CEILING` gives 100 once the target is 115), not shown by the log.
Twelve coordinators' drain logs hold refusals at a ceiling of 100.0%
(`foreman-20` 7 of them). Erlang's whole log has, by my count of
its `deferred: admission` lines, 70 pace refusals, 24 ceiling refusals and
11 for "preferred spend before expiry" (planning's displacement), among
389, over weeks.

Why no model could see the composing part, by the shapes above:

- **environment**: `admission_reservation_release.tla:FitTurnAdmitted`
  proves a fitting turn is admitted, but with one `Ceiling` and nothing
  else counted. It has no second ceiling, so it cannot show an exemption
  that is stricter than the rule it exempts from (100 against a
  `pool_target` of 115), and no pacing term at all.
- **resource**: the ledger's held charges, the chain holds and planning's
  held room are three claims on one headroom; each model proves its own
  claim fits with the other two at zero.
- Pacing and the outage path are in no model at all.

**Do the assumptions rule it out soundly?** No. Each model's ceiling is a
constant that the others' terms do not reduce, so each over-approximates
the headroom the real predicate leaves; a liveness property proved over too
much headroom does not carry to the real one (read: `Counted` in
`admission_reservation_release.tla`, `Held` in
`admission_quota_planning.tla`).

**Cost.** Small (inferred from the 1,177 measured states of the model it
would extend). `admission_reservation_release_test` has 1,177 distinct
states in 5 s (2026-11-17, lane-26, host, 1 TLC worker; captured,
"Measured and inferred" below).
`//formal:admission_reservation_release_paused_test`,
`admission_quota_planning_test`, `admission_test`,
`admission_reservation_ledger_test` and `admission_meter_coverage_test`
are small (inferred); each one's size is in its target's
`test.log`, or printed with `--test_output=all --ui_event_filters=+info`.
A product of all of them would be pointless; the proposal is one new module over
`admission_reservation_release`'s coordinators, turns, holds and lag, with
the predicate of `reserved_decision` written once: the meter, held charges,
an abstract chain hold and planning hold (nondeterministic amounts within
bounds, as environment), a pace line that is a function of the tick, the
ordinary ceiling `pool_target` with `Target` allowed above 100 and a
physical cap at 100, and an outage flag per turn with its own ceiling. The
added state is a few bounded integers and a flag per turn (inferred:
thousands to tens of thousands of states).

Properties to check there: (a) a quota-control coordinator's turn that fits
the physical meter is admitted (F1030's intent); (b) an exemption is
monotone: the exempt path admits every turn the ordinary path admits
(fails outside the ramp when `pool_target` > `OUTAGE_CEILING`; it is also
a pure predicate, so a unit test of `admit` over the targets is a cheaper
first check); (c) `FitTurnAdmitted` with every term present; (d)
`CeilingSafe` against the physical cap.

**Verdict: combine.** Owner: Erlang (admission and the planner, F1030's
owner). It is the model-first step F1030 asks for.

### 2.2 Admission's guarantee to its consumers (assume-guarantee)

**The interaction.** Three consumers assume admission eventually lets a
coordinator run, and admission promises nothing of the kind:

- `formal/foreman_inbox.tla:MaxDefers` is 1, with the comment "admission
  admits once a reading has changed what it sees"; `DeferredIsWoken` and
  `EveryMessageRead` are proved under that bound (read). The code it models
  is `tools/agents/foreman_session.py:defer` and
  `tools/agents/dashboard_lanes.py:sweep_deferred`, which sweeps every
  deferred coordinator after each reading, with no bound on how many
  refusals follow.
- `formal/foreman.tla:FairSpec` puts weak fairness on
  `Admit(r) \/ Refuse(r) \/ \E by \in Foremen : Start(r, by)`, so "a held
  run is eventually started ... or refused", and checks
  `QuotaEventuallyResumes` (read; `formal/README-foreman.md` names the
  quota it waited on returning as the reason).
- `tools/agents/liveness_scan.py:evaluate` skips the "unread, no drainer"
  finding for a deferred coordinator ("A deferred coordinator waits for
  admission, a stated reason the sweep retries, however old its unread",
  F983), so a coordinator deferred for ever is never reported.

Admission's side: Main 370's ruling (Main, relaying russ's goals of
2026-11-14; `docs/plan/followups/F941.tsv`), quoted in
`formal/README-admission-service.md`, is that "unrelated lower-priority
work may wait indefinitely under a pool filled by preferred work", and no
admission model has a liveness property for an arbitrary coordinator turn;
`FitTurnAdmitted` is the only one, for fitting turns (read).

**Scenario.** Lamport's inbox: every reading sweeps it (`Reading`,
`WakeDeferred`), every sweep is refused (on pacing, with the meter alone
past the line, 2.1), the inbox
model's second `Defer` is not in its state space, and the liveness scan
reports nothing: about 21 h with no finding (F1030's row).

**Sound?** No: the environment the inbox and the lifecycle assume is
stronger than what admission guarantees. Their liveness properties are
conditional on an unstated premise.

**Cost and alternative.** No product of `foreman_inbox` (38,261 distinct
states without crashes in 63 s, 2026-11-17, lane-26, host, 1 TLC worker,
captured below; 176,910 with one crash, cited from
`formal/README-foreman-inbox.md`, not run here) with admission is needed.
State the contract instead: admission guarantees, for the turns of a
named class (F1030's quota-control duties), "a waiting turn that fits the
physical meter is eventually admitted", checked in the model of 2.1; the
inbox model replaces `MaxDefers` by that premise (an unbounded `Defer`
with fairness that is conditional on the contract), and for every other
coordinator the premise is false, so its liveness must be weakened to
"deferred, or reported". The liveness scan's deferred exemption then needs
a bound: a deferral older than some number of readings is a finding (a
counted bound, not a timer).

**Verdict: assume-guarantee contract**, checked inside 2.1's model.
Owners: Erlang (admission's side), the inbox's and the scan's stewards
(the coordinator side; Main assigns).

### 2.3 The outage exemption against the holds (combine, in 2.1)

**The interaction.** On the outage path `_headroom_decision` sets the chain
holds to empty and `admit` skips `priority_refusal`
(`tools/agents/admission.py`, read). The chain holds exist so that
`formal/admission_chain_reference.tla:ChainConservation` and
`ReservationsFit` hold (the chain's reachable jobs are funded); planning's
held room exists for `formal/admission_quota_planning.tla:PreferredFunded`
(blocked preferred work whose block ends in time still fits).

**Scenario.** An outage's turns spend the room a chain held for its
workers, or the room planning held for B; when B's block ends, it no longer
fits. Both models prove their property with no outage work in them.

**Sound?** The exemption is russ's ruling (russ, 2026-11-16, in F998:
"Should outages be quota-burn-rate-exempt? If so, then that should be in
the tooling."), so
the violation is by design; but no model states the weakened properties, and
F1030's replacement must ("State the bound that keeps exempt spend finite
... and check it in the model").

**Cost.** Nil beyond 2.1: the exempt flag and the two holds are already
there. **Verdict: combine**, as properties of 2.1's model: each held amount
is protected except against exempt work, and exempt spend is bounded by
events (F1030). Owner: Erlang.

### 2.4 A failed durable point under `dcfs.tla` (tracked)

**The interaction.** `formal/durability.tla:DurablePointFails` models a
failed fsync of the WAL: every later commit is losable until the restart,
kSync commits included, since SQLite's recovery stops at the gap
(`formal/README.md:the-durability-model`). `dcfs.tla`'s crash states assume
it away: that README section says "`dcfs.tla`'s `dbOpts` makes the same
assumption as the abstraction above and does not model this", and
`formal/dcfs.tla:CrashSafe` quantifies over `dbOpts` only (read).

**Scenario** (failure). A durable point fails (cache disk I/O error); a
later mutation's phase 1 commits its dirty mark with kSync and reports
success; the backing changes; a power loss rolls the WAL back to the gap;
recovery finds no dirty mark and trusts the row, so the cache serves the
old entry. `dcfs.tla` cannot reach the gapped state; `durability.tla` has
no dirty marks or entries (inferred from the two models' variables;
`DirCacheFS::MakeCacheDurable` today logs the failure and the daemon goes
on, per the 25.28d step text).

**Sound?** No, but known: step 25.28d of
`docs/plan/phases/25-style-convergence.md` ("A failed cache fsync poisons
the cache") makes a failed durable point end the run with the cache
discarded, and its model half says so in the model. With the poison the
state is unreachable and the two models agree again.

**Verdict: no new combination; land 25.28d's model half** (M1 order,
`docs/plan/README.md`). Owner: Gray (durability).

### 2.5 Interrupts, file requests and a crash together (add a configuration)

**The interaction.** The dcfs chain is one composed model, but each
configuration switches parts on. Of the seven configurations with
`Interrupts = TRUE`, the two with file requests
(`MC_interrupt_files.cfg`, `MC_interrupt_borndirty.cfg`) have
`MaxCrashes = 0`, and the three with a crash (`MC_interrupt.cfg`,
`MC_interrupt_liveness.cfg`, `MC_interrupt_nolock.cfg`) have D's requests
only (read: the cfgs' `MaxCrashes` and `Requests`). So an interrupted
born-dirty create or write followed by a crash is in no configuration.

**Scenario** (interleaving, failure). A born-dirty `fcreate` is interrupted
at an interruption point after phase 1; the daemon crashes before the next
sync point; recovery must still treat F as dirty. Born-dirty recovery is
checked without interrupts, interrupts on files without crashes (inferred
that an interrupted request leaves the same durable state as a failed phase
3, which `known_bugs/borndirty_fill_unmarked_after_failed_phase3` covers;
not checked).

**Cost.** The base is `MC_interrupt_borndirty.cfg`, which has the
born-dirty requests and interrupts and no crash: 14,114 distinct states
(`formal/README.md:configurations` gives the same count; the run here is
`interrupt_borndirty_test` in 22 s on this tree, 2026-11-17, lane-26,
host, 1 TLC worker, captured below). The "about four" of that README
section is what step 22.5's arrival (`InterruptArrives`, at any step of a
request in flight) added to the interrupt configurations, not the cost of
interrupts in general. A crash multiplies the states by an amount
I have not measured; the born-dirty configurations with and without crash
cover different requests, so they give no ratio. A copy of
`MC_interrupt_borndirty.cfg` with `MaxCrashes = 1` is a new `.cfg` and a
`_tlc_test`, no new spec; inferred to stay within the medium tier (minutes),
starting from 14,114 states.

**Verdict: add the configuration.** Owner: Brooks (kernel boundary and file
semantics, until their sub-foremen exist).

### 2.6 Several lands against the gate's order (interface check)

**The interaction.** `formal/gate_order.tla` has one land; its README says
"in practice the cost is overlapping lands of several lanes ... which one
`Land` cannot express" (`formal/README-gate-order.md`). `land.py` today is
`land_lock.tla`'s scope `"45"`: the presubmit runs outside the land lock
(`formal/README-land-lock.md`, "What land.py does today (F722)"), so
several lands' presubmits run at once, and a land that finds its gate stale
regates, a second land claim.

**Scenario** (environment, resource). Two lanes' lands take turns holding
`lands-waiting`; a worker's non-land Bazel claim never passes
(`formal/gate_order.tla:OtherRuns` fails, the known limitation). That worker
holds its turn's quota charge while it waits, since a charge is released
only after completion and the lag (`admission_reservation_release.tla`), so
the starvation spreads to quota (inferred).

**Sound?** `land_lock.tla:Termination` assumes no live holder hangs, which
`gate_order.tla:LandRuns` gives for lands; the non-land side has no
guarantee, by Main's order (lands first, 2026-11-06). Accepted by design for
one land; not examined for several.

**Cost.** `gate_order` is two units and three claims; making `Land` a set
of two is a constant change plus a quantifier (inferred: small). No product
with `land_lock` (68,846 distinct states in 40 s, 2026-11-17, lane-26,
host, 1 TLC worker, captured below; `gate_order_test` is small,
inferred) is needed: `land_lock` supplies "at most N lands in
presubmit at once" as the environment.

**Verdict: interface check**: extend `gate_order` to a set of lands and
decide, with the result, whether a bound on non-land waits is wanted.
Owner: Hopper (tooling).

### 2.7 One request at a time (assume-guarantee, at the coroutine step)

**The interaction.** `durability.tla` ("Requests do not overlap: dcfs
serves one at a time"), `reval.tla` and `lifetime.tla` (each request one
step) and `ident.tla` ("Each request is one step") all assume one request
at a time (read: their header comments). `dcfs_base.tla` models requests
"interleaving at every backing syscall: the coroutine architecture the
design prepares for" (read). Production serves one request at a time today:
the comment on `dcfs/session_loop.cc:Process`, which
`SessionLoop::ServeNext` calls, says libfuse runs the op handler "inside
this call, on this thread" (read).

**Scenario** (interleaving), for when coroutines land: a request's durable
point (`FinishSyncPoint`) runs while another request has committed but not
replied, so `BoundAtRequestEnd`'s "ends with every commit durable" is about
a commit of a request still running; or a SETATTR of F's mode interleaves
with an OPEN's check in `reval.tla`'s terms (inferred).

**Sound?** Today, yes: the four models' assumption is the code's
behaviour. When the coroutine step lands, no.

**Cost.** A product with `dcfs` is out of reach (`MC_small` 1,869,733
states, cited from `formal/README.md:configurations`; `ident_power_oob`
1,562,849 alone, cited from the ident table at
`formal/README.md:configurations-3`; neither run here). The cheaper route
is the one `dcfs.tla` already offers: its effect points
(`ReplyObservable`) say each request takes effect at one step, which is
the premise the four models need, for D's requests. At the coroutine
step, extend that guarantee to the requests the four models take as atomic.

**Verdict: assume-guarantee**, triggered by the coroutine step: record the
premise in each of the four models as an explicit assumption that names
the step, so that the step cannot land without revisiting them. Owner: Gray.

### 2.8 The allocator's lock changed under its model (re-check)

**The interaction.** `formal/README-allocator.md` takes `Allocate` and
`Drain` as transactions under one dashboard lock. Since F998
(`7c787bf10`, landed without review) `tools/agents/dashboard_lanes.py`
allocates under its own `F_LOCK` while clerk drains still take the
dashboard lock; `f_number_max` reads the clerk queue and the last brief
outside the drain's lock (read).

**Scenario** (interleaving). A drain moves the queue to the brief between
the allocator's read of the queue and its read of the brief. The number is
still safe if `f_numbers.issued`, written only under `F_LOCK`, alone keeps
`NeverTwice` (inferred, since F524 allocations no longer go into the
queue).

**Verdict: re-check the model's premise** in the queued F998 review
(F1001): either the model splits the two locks and `NeverTwice` still
holds, or the README says why the queue and brief reads no longer matter.
Not a composition of two models; listed because the premise is shared with
the dashboard lock that the outage work holds. Owner: Fagan (F1001).

## 3. Left separate

- **`dcfs` and `reval`, `lifetime`, `ident`.** Each states its boundary
  with `dcfs.tla` and takes `dcfs.tla`'s guarantee as its premise:
  `reval.tla`'s `Init` "whatever is cached is right" is `dcfs.tla`'s
  `CacheNeverWrong`; `lifetime.tla` leaves the power loss's rollback to
  `dcfs.tla`; `ident.tla` takes the cached dentry "as the probe would"
  (read: `formal/README.md:the-revalidation-model`,
  `formal/README.md:the-lifetime-model`,
  `formal/README.md:the-identity-model`). Their shared state is the rows,
  and each premise is a property the other model checks: sound
  assume-guarantee, apart from 2.7.
- **`lifetime` and `ident`.** `ident.tla` keeps "only what it needs of the
  lifetime: a kernel inode per nodeid ... and a removed record from an
  unlink until the eviction"; `lifetime.tla`'s removed record lasts exactly
  that long (`NotRetiredWhileReferenced`). A power loss that resurrects a
  row is `ident.tla`'s (`ReuseDetected`, `GoneIsStale`); `lifetime.tla`'s
  kernel references are gone after any crash
  (`KernelForgotAfterCrash`). Consistent (inferred).
- **`dcfs` and `instance`.** `instance.tla` splits `dcfs.tla`'s one-step
  `Crash` into one release per lock and checks the next start finds the
  database free, which is `dcfs.tla`'s restart premise: a refinement of one
  action, sound (`formal/README.md:the-instance-model`).
- **`atime_matrix` and `dcfs_atime`.** The matrix chooses no design (russ:
  "I'm not endorsing it yet though"); when one is chosen, `dcfs_atime` must
  be that cell. A refinement to check then, not now.
- **`mergegate_combined` and `land_lock`/`land_hold`.** The combined
  model's `MainMoves` lets main move between a lane's evidence and its
  fast-forward without restriction; the land lock only restricts that, so
  the environment over-approximates the lands: sound.
- **`gate` and `lane_containment`.** `gate.tla` assumes every client sees
  the slots (a sandbox that does not breaks the claim); `lane_containment`
  binds the slots directory and its launcher refuses without it (the bug
  `private_gate_slots`): the guarantee meets the assumption.
- **`foreman` and `gate`.** Already an assume-guarantee boundary:
  `foreman_admission_test` reuses `gate_env_test`
  (`formal/README-foreman.md:admission-reuse`).
- **`gate_order` and `gate`.** `gate_order` takes units by count and leaves
  the flocks to `gate.tla`; its Admit fairness is `gate.tla`'s
  `EveryGateEnds` under strong fairness on re-granted locks. Consistent;
  the refinement is checked by `gate_queue_test` and `bazel_gate_test`, as
  its README says.
- **`foreman_inbox` and `land_lock`.** Both model the same ticket section
  (`land_lock.tla`'s header: "the section of
  tools/agents/foreman_session.py, modeled in formal/foreman_inbox.tla,
  extracted from queue() into a shared function"), on different
  directories: shared code, not shared state. A shared module would remove
  a duplicate, not a composition gap.
- **`flight_recorder`.** No code emits its events yet (`gap:` row
  `flight_recorder` in `tools/repo_shape_models.txt`). When S1 lands, the
  trace specs that read its files should take only a `complete` verdict as
  input; that is the contract to write then.
- **`admission_quota_reference` and its extensions, `admission_placement`,
  `admission_pool_service`, `admission_service`.** Offline oracles of
  intent (P1, P2, placement) over all arrivals; they are not models of the
  online predicate, so composing them with 2.1 adds nothing; 2.1 judges the
  online predicate.
- **Several chains from one quota** (`admission_chain_reference`) is a
  composition gap already tracked as row F959
  (`formal/README-admission-quota-reference.md`, "Live structure").

## 4. Ranking

Risk is the chance of a real bug in production now; cost is the work to
check it.

| Rank | Candidate | Risk | Cost | Verdict |
|---|---|---|---|---|
| 1 | 2.1 admission's terms together | observed, on three things: the local `pools.toml` note (the only source that names finished turns: their held charges refusing at the ceiling with the meter below it); the outage ceiling of 100 against the target of 115, observed on 2026-11-17 while the target was 115, and a gap again whenever `pool_target` is above 100 (with the reserve at 0 and outside the ramp, whenever the target is); and Erlang's refusals on 2026-11-16/17, about 18 h, at ceilings it passed only with the reserved points (`Ledger.reserved`: running turns' reservations and completed charges not yet released; the log does not split them). Erlang's earlier starvation, 2026-11-13 (F888), was the burn budget F941 removed | small model (inferred), seconds of TLC (inferred) | combine |
| 2 | 2.2 admission to its consumers | observed: Lamport refused on pacing about 21 h on 2026-11-16/17, reported by nothing | inside 1, plus two model edits | assume-guarantee |
| 3 | 2.3 exemption against holds | by design, unstated | inside 1 | combine (properties) |
| 4 | 2.4 failed durable point | real but rare (cache disk error, then power loss) | planned (25.28d) | land 25.28d |
| 5 | 2.5 interrupts, files and a crash | unknown; one unchecked cell | one cfg, minutes | add configuration |
| 6 | 2.6 several lands | known limitation, made common by scope "45" | small model change | interface check |
| 7 | 2.7 one request at a time | none until coroutines | an assumption per model | assume-guarantee, at that step |
| 8 | 2.8 allocator lock | low (issued file) | a review item | re-check |

## Measured and inferred

Measured, with a capture: the four cells whose counts the cost paragraphs
lean on, run again on this tree on 2026-11-17 in lane-26, on the host
under Bazel's linux-sandbox with 1 TLC worker. The capture is the stdout
and stderr of one pipeline, `tee`d through `bash -c` with `pipefail`;
its header names the pipeline. The run's output was first written to
`/tmp/lane26-run5.txt`, against the rule
`docs/rules/process/worker-readable-scratch.md`, which puts scratch under
`LANE/.review/`; the script then prefixed the header and wrote the
committed capture, whose body is that output byte for byte.
`--ui_event_filters=+info` is in it because the repository's `.bazelrc`
filters out Bazel's INFO events, and `--test_output=all` prints each
test's log as one. The counts and times below are TLC's own lines in that
capture. Bazel ran all four, none cached:

```capture=docs/plan/notes/formal-composition-sweep-2026-11-17/captures/tlc-counts.log
//formal:admission_reservation_release_test                              PASSED in 6.6s
//formal:foreman_inbox_test                                              PASSED in 63.9s
//formal:interrupt_borndirty_test                                        PASSED in 23.8s
//formal:land_lock_test                                                  PASSED in 41.1s

Executed 4 out of 4 tests: 4 tests pass.
```

`admission_reservation_release_test`:

```capture=docs/plan/notes/formal-composition-sweep-2026-11-17/captures/tlc-counts.log
3909 states generated, 1177 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 22.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 4 and the 95th percentile is 3).
Finished in 05s at (2026-11-17 17:46:23)
```

`interrupt_borndirty_test`:

```capture=docs/plan/notes/formal-composition-sweep-2026-11-17/captures/tlc-counts.log
37774 states generated, 14114 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 33.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 8 and the 95th percentile is 4).
Finished in 22s at (2026-11-17 17:46:47)
```

`land_lock_test`:

```capture=docs/plan/notes/formal-composition-sweep-2026-11-17/captures/tlc-counts.log
132368 states generated, 68846 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 27.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 7 and the 95th percentile is 3).
Finished in 40s at (2026-11-17 17:46:57)
```

`foreman_inbox_test`:

```capture=docs/plan/notes/formal-composition-sweep-2026-11-17/captures/tlc-counts.log
97344 states generated, 38261 distinct states found, 0 states left on queue.
The depth of the complete state graph search is 56.
The average outdegree of the complete state graph is 1 (minimum is 0, the maximum 4 and the 95th percentile is 2).
Finished in 01min 03s at (2026-11-17 17:47:51)
```

TLC's timestamps (17:46 to 17:47) are UTC. In
`docs/plan/notes/formal-composition-sweep-2026-11-17/captures/tlc-counts.log`
the header dates the run's start 2026-11-17 09:38:17 PST; TLC's first
start is stamped 17:46:18 UTC, which is 09:46:18 PST, eight minutes
later (read as PST it would be eight hours after the run began), and its
last finish 17:47:51 UTC, about 93 s after its first start. Bazel's
summary gives 95.209 s elapsed, which leaves about 2 s for the build. So
the eight minutes came before Bazel's command started: the gate's wait
(inferred). TLC's times depend on the host's load; its counts do not. No
other count from a run is quoted here. The README counts the note uses
are cited, not run here: 176,910 (`formal/README-foreman-inbox.md`),
`MC_small`'s 1,869,733 and `ident_power_oob`'s 1,562,849
(`formal/README.md`), and the README's own 14,114 beside the run's in
2.5. The refusal counts in the drain logs are my counts of their lines.

Read, not run: every cited symbol and README section; the code paths of
`admission.py`, `foreman_session.py`, `liveness_scan.py`,
`dashboard_lanes.py` and `session_loop.cc` named above.

Inferred, marked where used: the state-space estimates of the proposed
models and configuration; that the cells with no count here are small
(the other admission cells in 2.1, `gate_order_test` in 2.6); the dcfs
scenario of 2.4 (from the models' variables and the step text, not from a
TLC run); the equivalence of an interrupted born-dirty create and a
failed phase 3 (2.5); quota spreading from gate starvation (2.6); the
allocator's safety by the issued file (2.8); which of the 100% refusals
were outage turns (2.1).
