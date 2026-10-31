# P6-1: design of dcfs's own rename tests (draft)

Step P6-1d, 2026-10-31. Status: DRAFT, for russ's review before any code
(the brief's change 4). The first slice of the P6 trial
(`docs/plan/followups.tsv` F297). Written under
[design from the intent](/docs/rules/process/design-from-intent.md) and
[formal model everything](/docs/rules/process/formal-model-everything.md):
the model slice comes first (section 3), the tests after it (section 4).
Citations are `file:line` in this checkout (main at `1245c0b0`); what was
not verified is marked **(unverified)**.

## 0. Audit of the rename coverage that exists

Coverage is not zero. What exists, by layer, and what each compares:

**The model.** `formal/dcfs.tla` has rename within one directory D, flags 0
only (`formal/dcfs.tla:1078`): resolve (`R0`, `:1081`), phase 1 (`R1`,
`:1097`), the backing `renameat2` that moves `n` over `m` atomically or
fails ENOENT (`RSys`, `:1109`), phase 3 (`R3`, `:1127`), the failure path
(`Fail` and `RFail2`, `:984`, `:1140`). Its named actions are at
`:1903-1910`. Properties that cover rename today, not by name:
`CacheNeverWrong` (`:2265`), `CrashSafe` (`:2304`), `CrashRefines`
(`:2456`), `TriState` (both names unknown from phase 1 to End, `:2283`,
`:2289`), `EffectAtSyscall` (what any observer sees of D changes only at
the backing syscall, `:2497`), `ReplyObservable` (every reply is one the
backing gave at an instant of the request's window, `:2581`), and the
dirty-set conditions (`:2387-2421`). Known bug: `BugRenameStaleSource`
(`:58`, `:1094-1100`; `formal/known_bugs/rename_stale_source.tla:4-27`,
expected `CacheNeverWrong` violated). What the model does not have:
a second directory (the cross-directory rename), `RENAME_NOREPLACE` and
`RENAME_EXCHANGE`, a rename that replaces a directory or moves one with
children, hard links, and every errno but ENOENT (`:192-195`: "Every
other errno ... is one the model never replies; a trace with one is cut
there"). No property is named for rename atomicity.

**Trace validation.** `formal/Trace.tla` follows rename's events
(`T_RenameResolveDst`, `T_RenamePhase1`, `T_RenameSyscall`,
`T_RenamePhase3`, `T_RenameFailed`, `T_RenameFailed2`:
`formal/Trace.tla:471-544`). `//test/qemu:trace_rename_test` replays
`guest/rename.sh`'s traces, and a trace may end at the cuts
`cross-directory-rename`, `rename-flags`, `link`, `dir-itself`, `boundary`
and `failed` (`test/qemu/BUILD.bazel:1877-1881`): exactly the cases the
model lacks, so the traced runs check little past the first such step.

**Guest tests (QEMU, root).** `test/qemu/guest/rename.sh` (563 lines,
`//test/qemu:rename_test`, `test/qemu/BUILD.bazel:1116-1121`). Each case
checks `/src` (the backing) against values the script expects, and `/mnt`
after a cache drop with zero sectors read (`check_src`, `check_cold`,
`rename.sh:78-105`):

| Case | Line | Asserts |
|---|---|---|
| rename-same-dir | 328 | inode moves, old name absent, listing |
| rename-across-dirs | 338 | same, two directories |
| rename-replace | 348 | over a file; replaced row deleted (ESTALE handle) |
| rename-noreplace-eexist | 368 | EEXIST, both names unchanged |
| rename-exchange | 382 | two files swapped, contents and inodes |
| rename-dir-with-children | 400 | cached subtree follows, `..` right |
| rename-dir-over-empty-dir | 416 | replaced directory's row gone |
| rename-into-boundary, rename-stub-exdev | 440, 448 | EOPNOTSUPP, EXDEV at a stub |
| listing-matches | 461 | whole-tree stat of `/src` equals `/mnt` |
| restart-persists | 488 | the results survive a restart, warm |
| phase3-failure-still-succeeds | 529 | a failed phase 3 still replies 0 |

The oracle is hand-written expected values, not the backing's own answer
to the same call: no case runs the operation on a native filesystem and
compares. It runs on ext4 only (one target). Failed renames covered: one
(EEXIST). No concurrency.

pjdfstest's `rename/` directory runs through dcfs as the shard `rename`
(`test/qemu/guest/pjdfstest_rename.sh:4`, `test/qemu/BUILD.bazel:1260-1267`;
the suite is `third_party/pjdfstest/`). It is the errno coverage that
exists (ENAMETOOLONG, ENOENT, ENOTDIR, EISDIR, ELOOP, EPERM for sticky and
flags, EXDEV, EINVAL into a subdirectory, EACCES, EROFS, EFAULT, ENOTEMPTY,
ctime updates) **(unverified: by the suite's file names, not its text,
which the brief kept out of reach)**. Its oracle is pjdfstest's expected
values for a POSIX filesystem, not the backing's.

Crash tests: `fault_power.sh`'s `frozen_rename` (a rename held in phase 2,
power cut, old names served and the dirty row recovered:
`test/qemu/guest/fault_power.sh:271-337`; `fault_power_kill_test` with a
real kill, `test/qemu/BUILD.bazel:611-635`); `fault_ace.sh`'s `rename`,
`replace` and `xrename` (cross-directory) operations with a power cut
after them (`test/qemu/guest/fault_ace.sh:107`, `:139-142`;
`fault_ace_fs_test` on xfs and btrfs, `test/qemu/BUILD.bazel:742-762`) and
the mixed sequences `rename:sync:lookup:listing` and
`rename:dropahead:crash3:dropahead` (`test/qemu/BUILD.bazel:781`). Their
oracle is "served equals backing" after recovery.

**Unit tests (`qemu_cc_test`).** `dcfs/dir_cache_fs_test.cc`: renames of
an open file and during a writable open, release, chmod or another
mutation, refusing nothing (`:1925-1949`); a rename over an open file
retired at the last release (`:5634`); EXDEV and ESTALE at a stub
(`:5287-5289`, `:5370`); the invariant checker's `no-phase-1-refusal`
death tests (`:6164`, `:6198`); interrupted renames (`:8879`, `:8937`,
`:9411`, `:9422`); recovery after renames (`:10099-10105`).
`dcfs/metadata_cache_test.cc:332` (`RenameAcrossParents`), `:1545`
(`BeginRenameAndBeginRemoveRefuseNothing`); `dcfs/backing_test.cc:1525`
(sticky bit); `dcfs/syscalls_test.cc:189`, `:203` (the `renameat2`
wrapper).

**Headline.** About 14 guest cases, the pjdfstest `rename/` shard, 5 crash
scenarios and about 20 unit cases. Gaps: no differential oracle; no
filesystem matrix for the guest cases; one failed-rename errno of dcfs's
own (EEXIST) beyond pjdfstest; no concurrent observer; no atomicity
property in the model; the model has neither two directories nor the
flags.

## 1. Intent

The goal: dcfs behaves exactly like its backing for rename, through
errors, concurrency and crashes. russ, 2026-10-10 (`docs/design.md:183-196`):
"If the syscall is supposed to be atomic (like `rename`), then ours
_must_ be atomic (even if that means an infinite retry loop internally)";
so "an internal conflict is resolved by waiting or by retrying without
bound, never reported" (`docs/design.md:194-196`). And "No stronger and
no weaker guarantees" (`docs/design.md:167-171`).

The costs russ named. Trust: the moratorium was imposed because of
"repeated breakages and then repeated nearsighted attempts to fix it"
(russ, 2026-10-29, F297); the trial is how he decides to widen product
work again. No regressions, and no weakening of a test to make it pass
(`AGENTS.md`, "Test first"; [style 2](/docs/rules/style/test-first.md)).
russ, 2026-10-31: "Ok, the P6 trial is approved"; "dcfs will request
parallel directory operations when it's multi-threaded" (the brief's
change 2).

The trial is narrow: a model slice and tests, no product change. A product
bug a test finds is reported (a row in `docs/plan/followups.tsv` and the
step report). In the model it lands in the existing form for a violation
the real configurations must not have: a `formal/limitations/` case
expecting the counterexample, until a fix. A red guest test stays on its
branch with its failing log; nothing merges red, and no test is written to
expect a wrong answer. A fix is its own slice, designed from its intent,
after russ's ruling, unless it is the test's own prerequisite (the test
cannot run at all without it), which goes to russ the same way.

## 2. Requirements

(to fill)

## 3. Properties and the model

(to fill)

## 4. Test design: the tests that fail first

(to fill)

## 5. Environment and incident history

(to fill)

## 6. Slices, order and open questions

(to fill)

## Appendix A. Requirements table

(to fill)

## Appendix B. Test table

(to fill)
