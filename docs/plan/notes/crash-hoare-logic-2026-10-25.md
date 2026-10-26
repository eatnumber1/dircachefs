# Crash Hoare Logic for dcfs: what to adopt, and how to keep it

Researched by: claude/claude-sonnet-5-5
Fact-checked by: agy/gemini-3.8-flash-medium
Question (russ, 2026-10-25): does it
make sense to adopt Crash Hoare Logic proofs in dcfs, and if so which mechanical
ways keep the adopted ideas in use. Read-only research; commits nothing.
Inferences are marked INFERENCE; claims not verified are marked UNVERIFIED.
Papers are cited by URL and section; page numbers are the printed ones. The work
was not delegated (no lane was named in the brief).

## Answer in brief

Do not adopt CHL proofs of the C++. Adopt the ideas, and note that the TLA+
model already holds four of them. What is missing is on the code side:

1. a crash at every protocol hook of the binary, with power-loss states and
   recovery re-run (F185 (4));
2. a ledger of the environment axioms, each with the test that validates it,
   checked by a lint (the analogue of Coq's `Print Assumptions`);
3. one crash-condition column in the action map that F183 plans, so a new action
   cannot arrive without a stated crash condition or a gated exemption.

Section 5 gives the mechanisms; the strongest are the ledger and the
hook-by-hook crash coverage, and the weakest is a bare "every action has a crash
condition" lint, which would mostly check that a table was filled in.

## 1. What the sources say

- **CHL and FSCQ.** "Using Crash Hoare Logic for Certifying the FSCQ File
  System" (2015, SOSP), https://pdos.csail.mit.edu/papers/fscq:sosp15.pdf. CHL
  "extends traditional Hoare logic with a crash condition, a recovery procedure,
  and logical address spaces" (abstract). A specification has a precondition, a
  postcondition and a crash condition that names the disk states just before a
  crash (Fig. 3, §3 "Crash conditions", p. 5). The proof obligations are one
  pair per step of a procedure: the step's precondition follows from the running
  condition, and "the step's crash condition implies p's crash condition" (§4
  "Proving specifications", p. 9). Recovery is idempotent when "its crash
  condition implies its precondition", so CHL proves the spec with recovery from
  the spec without it (§3 "Recovery execution semantics", Fig. 6, p. 7; §4, p.
  9). The authors abandoned a simulation approach because without crash
  conditions "it was difficult to prove the idempotence of log recovery" (§8, p.
  16). Cost: about a year and a half of a small team, over thirty thousand lines
  of code and proof, 11 hours to check the proofs (§6, p. 13). FSCQ is a FUSE
  server extracted to Haskell, which joins the trusted base (§6, p. 13), and it
  lacks fsync and multiprocessor support (§1, p. 2). Its end-to-end check of the
  axioms is testing: it enumerated crash states of a workload and ran fsstress
  (§7 "Crash recovery", p. 15). Its repository calls itself an "Unmaintained
  research prototype" (https://github.com/mit-pdos/fscq).
- **DFSCQ.** "Verifying a high-performance crash-safe file system using a tree
  specification" (2017, SOSP),
  https://6826.csail.mit.edu/2017/papers/dfscq:sosp2017.pdf. A "metadata-prefix"
  specification with tree sequences states what a crash may leave after fsync
  (abstract, §5). Its fsstress run crashed the FUSE driver, a bug in unverified
  Haskell bindings that "reflects the fact that DFSCQ has a large TCB" (§7 "Are
  DFSCQ specs correct?").
- **Argosy.** "Argosy: Verifying Layered Storage Systems with Recovery
  Refinement" (2019, PLDI), https://pdos.csail.mit.edu/papers/argosy:pldi19.pdf.
  Reimplements CHL in Coq, generalizes it to non-deterministic crash behavior,
  and keeps the idempotence condition so that "the developer can reason about
  recovery using only its specification" (§1).
- **Perennial and GoJournal.** "Verifying concurrent, crash-safe systems with
  Perennial" (2019, SOSP),
  https://pdos.csail.mit.edu/papers/perennial:sosp19.pdf; GoJournal (2021,
  OSDI), https://pdos.csail.mit.edu/papers/gojournal:osdi21.pdf. Crash reasoning
  becomes crash invariants on Iris (§5). Go code is verified through Goose, a
  subset of Go plus a translator whose output Perennial trusts (§6, §9 "Trusted
  computing base"); Goose models a process crash as losing memory and
  descriptors while "All file data is persisted" (§6 "Modeling the file
  system"). GoJournal found a concurrency bug "even though GoJournal has many
  unit tests" (abstract; §8 "Verification prevents bugs"). Perennial's
  repository now describes a Lean 4 port
  (https://github.com/mit-pdos/perennial).
- **Outside Coq.** "PoWER Never Corrupts: Tool-Agnostic Verification of Crash
  Consistency and Corruption Detection" (2025, OSDI),
  https://www.usenix.org/system/files/osdi25-leblanc.pdf, says CHL "is currently
  only supported by Rocq-based verification tools" and that the Verus team "has
  no plans to support CHL" (§2 "Formal verification of crash consistency"). Its
  alternative encodes crash consistency as preconditions on writes, usable in
  Dafny and Verus, and proves recovery writes need "that recovery is idempotent"
  (§3). DaisyNFS, https://www.usenix.org/conference/osdi22/presentation/chajed,
  verifies the NFS operations in Dafny by isolating crash safety in a
  transaction layer (GoTxn). I found no CHL for C++ or Isabelle (searched once;
  UNVERIFIED as an absence).
- **Yggdrasil.** "Push-Button Verification of File Systems via Crash Refinement"
  (2016, OSDI),
  https://www.usenix.org/system/files/conference/osdi16/osdi16-sigurbjarnarson.pdf.
  Crash refinement: every state the implementation can leave, crashes included,
  is a state the specification allows (abstract; Def. 2, §3). Recovery
  idempotence is r(s, true) = r(r(s, b), true) (Def. 3, p. 7). It needs finite
  code, bounded loops and a Python subset, and no concurrency (§3, §6). Its
  trusted base includes "FUSE and the Linux kernel" (§2). It found an Arrakis
  log whose recovery "was not idempotent" (§5). Related work (§9) names FSCQ's
  CHL, Flashix, FiSC, eXplode, and ELEVEN82.
- **Testing form.** "Using Lightweight Formal Methods to Validate a Key-Value
  Storage Node in Amazon S3" (2021, SOSP),
  https://www.cs.utexas.edu/%7Ebornholt/papers/shardstore-sosp21.pdf (§5) checks
  an executable reference model after random `DirtyReboot` operations, with a
  persistence property and a forward-progress property; an exhaustive
  block-level variant "has not found additional bugs".

Reading across (INFERENCE): the proof route needs a verified language
(Coq/Haskell, Go through Goose, Dafny or Verus) and a single-threaded
transaction layer under it. The specification discipline transfers to any tool:
a crash condition per step, recovery as a specified procedure, idempotence,
crash refinement against the environment's own crash outcomes.

## 2. Applying it to dcfs: axioms and their validation

dcfs is C++ over libfuse, a kernel, a backing filesystem and SQLite. No source
above verifies C++. A proof would also stop at an axiom boundary, and several of
dcfs's crash-related bugs sit at that boundary (INFERENCE from the log entries
below). Each axiom the model uses, with what validates it:

| Axiom | Model | Validated by | Gap |
|---|---|---|---|
| A daemon crash keeps both disks (page cache) | `DaemonCrash`, `formal/dcfs.tla:1916-1918` | `docs/design.md:1454-1460`; `test/qemu/guest/crash.sh`; a killed process releases its files, `test/qemu/guest/kernel_facts_test.cc:1113` | none known |
| SQLite WAL: a normal commit may be lost, survivors are a prefix, a kSync commit survives | `dbOpts`, `formal/README.md:213-225` | `sqlite_durability_test` (`test/qemu/BUILD.bazel:650`) under dm-log-writes | one WAL regime only; "crashes inside a checkpoint are not tested" (`docs/design.md:1479-1480`) |
| The backing filesystem's power-loss states | `Reorder` regimes, `formal/README.md:565-600` (from Ferrite and DFSCQ) | `fault_power_test` cuts real disks at placed points (`test/qemu/guest/fault_power.sh:1-45`) | no replay of backing-filesystem crash states against the regime found (UNVERIFIED as an absence) |
| `syncfs` success means durable | `Syncfs`, `formal/dcfs.tla:453` | `fault_shutdown` tests; ext4 6.12 answers success after shutdown, writing nothing (`docs/design.md:1543-1546`) | a CHL spec would have taken the false axiom as given |
| Kernel serializes D's operations | `KernelDirLock`, `formal/README.md:183` | `MC_nolock.cfg` checks without it | UNVERIFIED: no guest test found that checks the lock |

Two lessons (INFERENCE): FSCQ and DFSCQ validated their axioms by testing (§7 of
each), as dcfs does; and a proof cannot catch a wrong axiom. Example: step
12.6b's HIGH bug, recovery clearing probed rows without `syncfs`, was invisible
to the model "because a daemon crash made backing writes durable"
(`docs/plan/log.md:1559-1561`). The fix split `PowerLoss` from `DaemonCrash`
(`formal/dcfs.tla:1911-1918`; `docs/plan/log.md:1602-1603`). F177's per-call
effect classes (`docs/plan/followups.tsv:160`) are a further axiom family.

## 3. Where the model already stands

| CHL-family idea | dcfs today |
|---|---|
| Crash condition at every step | `CrashSafe` is checked in every state over every disk state a crash may leave, "without taking the crash" (`formal/dcfs.tla:2253`; `formal/README.md:394`). That covers each step. |
| Recovery as a procedure that crashes and restarts | `Crash` is enabled in every mode but "down" (`formal/dcfs.tla:1923-1925`); `RecoveryIdempotent` is `CrashSafe` in the recovery modes (`:2264-2267`); `known_bugs/recover_clears_dirty_first` breaks it (`formal/README.md:850`). A review found a tautological fixpoint conjunct in its first version (`docs/plan/log.md:1513-1515`); the current definition has none. |
| Crash refinement | `CrashRefines`, for D only (`formal/dcfs.tla:2405-2408`; `formal/README.md:395`). |
| Crash precondition on a write (PoWER) | `DirtyBeforeChange` and `ClearOnlyAfterSync` (`formal/dcfs.tla:2336-2362`); the runtime checker asserts the dirty row at every `BackingCall` (`dcfs/testonly/invariant_checker.h:14-20`, `dcfs/protocol_events.h:736-738`). |
| Metadata-prefix crash states | `Reorder` (`formal/dcfs.tla:46`, `formal/README.md:565-600`). |
| Frame (untouched state stays) | the recorder checks that no other directory's state changed (`formal/README.md:1036-1090`, the `MutationBegun` and `InodeForgetting` rows; INFERENCE that this is a frame check). |
| Testing the axioms | crash and power guests, fault sweep, trace validation (§4). |

Gaps against the sources: the model's crash condition is global, not tied to a
code hook; recovery has two scripted crash points on the code
(`dcfs/BUILD.bazel:1845`; `formal/README.md:1383-1408`), not one per step; the
fault sweep fails each backing call once and then recovers
(`dcfs/dir_cache_fs_test.cc:290-296`; `docs/plan/log.md:1527-1528`), which is an
error injection and not a crash.

## 4. Recommendation: adopt parts

**No proofs.** Cost, from FSCQ above, for a feature set smaller than dcfs's, and
no CHL for C++ (§1). INFERENCE on scale: dcfs's non-test sources are about
twenty-three thousand lines (`wc -l` of `dcfs/*.cc`, `dcfs/*.h` without tests).
Several logged crash bugs sit at the environment boundary (§2), where a
proof gives nothing.

**Adopt these**, in order of value for cost (cost in agent-steps, INFERENCE):

| Idea | Cost | Would have caught or will catch |
|---|---|---|
| **Crash at every hook on the binary** (F185 (4)): at each `ProtocolEvents` hook and each `BackingCall`, stop the daemon (and, with dm-log-writes marks, lose unsynced writes), restart, trace-validate recovery, run the invariant checker | medium: reuses `FaultSweep` hooks (`dcfs/dir_cache_fs_test.cc:290-296`), `trace_crash_during_recovery_test` and the dm-log-writes tooling | The 23.11 latent bug, a crash between a create's syscall and phase 3 (`docs/plan/log.md:2265-2268`), found by model and review; the sweep would find it only with an oracle that checks a saved handle (INFERENCE). Mutation survivors `FsyncDirFd` and `ProbeRecoveredRows` (`tools/mutation/README.md:213-216`) are crash-path code that survived the sampled mutation run (INFERENCE that this harness kills them). |
| **Recovery re-run at every recovery step**: crash inside `StartRun`, the recovered-rows probe loop and its delete, then recover again | low-medium: extends the two scripted points | 12.6 (`docs/plan/log.md:1505-1509`): recovery cleared the dirty set before the probe, found in the model; the code has only the first-probe fault. Its later probes and the final delete have no crash test (INFERENCE from the README's list of two faults). |
| **Environment-axiom ledger** (§2 table as data, checked) | low | 12.6b (axiom wrong in the model, `docs/plan/log.md:1559-1561`) and ext4's `syncfs` after shutdown. It would list the SQLite checkpoint gap. |
| **Crash-condition column in the action map** (F183) | low once F183 exists | New actions that change `bCur`, `dbCur` or recovery state without a stated crash property. Crash F1 and `sync_during_mutation` already have known-bug variants (`formal/README.md:841`, `:851`). |
| **Literal Yggdrasil idempotence**, `Recover` applied twice equals once | very low; INFERENCE: of little value, as 12.6's review found the fixpoint form tautological (`docs/plan/log.md:1513-1515`) | Nothing the invariant does not. Skip. |

Not adopted: logical address spaces and separation-logic framing (the model
tracks one directory; the recorder's frame check serves), proof automation, a
second spec language.

## 5. Mechanical ways to keep it

Existing shapes to reuse: a rule file's `mechanized:` must name a Bazel target,
a `repo_shape` check or a style matcher (`tools/repo_shape.py:1207-1245`);
golden lists that only shrink (`tools/repo_shape.py:1612-1634`); russ-gated
files (`tools/gated_files.txt:1-8`); SANY-based lints of `formal/`
(`formal/README.md:2009-2045`); TLC coverage goldens
(`third_party/tlaplus/tlc.bzl:133-139`, `formal/coverage/MC_small.txt:26`);
build-graph goldens (`tools/backing_syscalls_users.py:1-10`); TLA+ mutation
(`tools/mutation/README.md:225-235`). All mechanisms below are INFERENCE
(proposals); none exists.

**M1. One action ledger.** Extend F183's data file
(`docs/plan/followups.tsv:166`) with columns `crash_class` and `crash_property`,
one row per action of `Next`. `crash_class` is one of `backing-change`,
`db-durable`, `db-normal`, `dirty-clear`, `recovery`, `environment` (`Crash`,
`PowerLoss`), `memory-only`. A `spec_check` pass, using the frame analysis that
already finds which variables an action primes (`formal/README.md:2024-2032`),
requires `memory-only` exactly for actions that prime none of `bCur`, `bSeq`,
`dbCur`, `dbOpts`, and requires `crash_property` to name a defined, configured
invariant or action property for the other classes. Fails: Bazel test on the
host, naming the action and the spec line. Cannot catch: a property that names a
real check and says nothing; M2 covers that.

**M2. Every crash property is violated by some test.** A lint over `BUILD`
`expect_violation` strings: each `crash_property` appears in at least one
`known_bug_*` or `premise_*` expectation. Exempt properties sit in a golden that
only shrinks and is russ-gated (today's two, `BackingAtSyscall` and
`KernelForgotAfterCrash`, are named at `formal/README.md:905-909`). Fails when a
property is added with no breaker. Cannot catch: a breaker that breaks it for an
irrelevant reason. Back it with TLA+ mutation
(`tools/mutation/README.md:225-235`) of the crash operators: a survivor in
`Crash`, `PowerLoss`, `Recover*` or the properties blocks, as F185 (6) proposes
for hook sites (`docs/plan/followups.tsv:168`).

**M3. Recovery steps are crashable.** A `spec_check` rule: every action whose
guard names a recovery mode and that primes `dbCur` also primes `mode`. That
keeps each recovery transaction a separate crash point (the lesson of
`BugModes`' `recover2`, `formal/dcfs.tla:2003`). Add a per-mode crash ghost to
the coverage golden, so that `CrashRecovering` fires in each mode, not in one
(it is a single counter today, `formal/coverage/MC_small.txt:26`). Cannot catch:
a recovery step the model merges into another.

**M4. Hook-by-hook crash coverage.** The F185 harness records the hooks at which
it stopped the daemon; a golden `dcfs/crash_points.txt` lists each hook of
`dcfs/protocol_events.h` with a count. A host test parses the header's hook
names and fails on a hook that is neither in the golden with a count above 0 nor
in the exempt list. Counts cannot fall to 0; the exempt list only shrinks and
additions are russ-gated (F183's untraced list is the same pattern,
`docs/plan/followups.tsv:166`). Where: the guest test writes the list, a host
test compares. Cannot catch: that the workload reaches a hook in the
interleaving that matters, or that the oracle after recovery is strong enough.
It covers daemon crashes unless the dm-log-writes marks are in.

**M5. Axiom ledger lint.** `formal/axioms.tsv`: id, statement, the model
constant or operator, the test target and test name that validate it, the kernel
and filesystem scope. A `repo_shape` check requires that the target exists
(`is_check`, `tools/repo_shape.py:1207`), the test name exists in the named
source (`TEST(Suite, Name)`), and every `CONSTANT` of `dcfs.tla` that selects an
environment behaviour (`Reorder`, `KernelDirLock`, `DirFsyncPersistsFiles`:
`formal/dcfs.tla:46,91`) has a row. A row whose gap is known says so in a `gap`
column that a new row cannot leave empty. Fails at `bazel test //tools/...`.
Cannot catch: a wrong statement or a test that does not test it; that is the
ledger's honest limit, and the same as `Print Assumptions`' (FSCQ §6, p. 13).

**M6. Durability doors.** A style matcher in the manner of
`tools/style_matchers/backing_door_guard.query`: a `kSync` commit, a `syncfs`
wrapper call or a `ClearDirty` call is allowed only in functions that carry a
`// Model: <action>` comment (the 42 such comments in `dcfs/protocol_events.h`
are the precedent); an allowlisted function must be a row of M1. This keeps
crash reasoning in the places the model describes, the DaisyNFS lesson (§1).
Cannot catch: a durable step hidden in a helper the matcher does not see.

**M7. A hook-site change needs the model or a reason.** F183's last sentence
(`docs/plan/followups.tsv:166`) in the style of the `Russ-approved:` trailer
check (`tools/gated_files.txt:1-8`): a diff that touches a `Model:` site and no
file under `formal/` needs a `Model-unchanged:` line in a commit message. This
gives teeth to a rule that has `mechanized: none` today
(`docs/rules/style/protocol-change-updates-model.md:4`). Cannot catch: a line
written without thought; review reads it.

**M8. Rule files.** One rule per mechanism, `mechanized:` naming the check
(`repo_shape.py:1233`); a `rule_in_no_index` failure keeps it in an index. M2's
and M4's exemption lists go into `tools/gated_files.txt`.

Order (INFERENCE): M5 and M1 first (data and lints, no new harness), M3 with
them; M4 lands with the F185 harness, M6 and M7 after.

## 6. Limits of this note

Fetched: the papers and pages cited, as extracted text; the DaisyNFS and GitHub
pages through a summarizer, so their wording is paraphrase. UNVERIFIED: the
absences marked above; the 42 `Model:` count is a `grep -c` of
`dcfs/protocol_events.h`; the cost estimates are mine.

## 7. Decision (russ left the choice to the orchestrator, 2026-10-25)

Adopt M5 (the axiom ledger and its lint, a new step, first), M1 (into
F183's map), M3 (into F182's ratchet), M4 (into F185), M7 (into F183) and
M2 (every crash property is killed by a known-bug config). Defer M6. No CHL
proofs. Nothing is built now: the work sits after the speed steps and F194.
The follow-up row is F196 (added by the clerk queue).

## 8. Fact check (agy/gemini-3.8-flash-medium, read-only, 2026-10-25)

`research_check.py` passed first. The checker read the sources from the main
checkout and the cited papers and pages, and reported every claim it checked
(the note's lines 30 to 263) as `supported`, none as `not supported` or
`cannot tell`; no correction was needed. The orchestrator re-checked two of
them directly: `grep -c Model: dcfs/protocol_events.h` gives 42, and
`DaemonCrash` is at `formal/dcfs.tla:1916-1918`. The full report is not kept
(it is under `.review/` in lane-6, gitignored).
