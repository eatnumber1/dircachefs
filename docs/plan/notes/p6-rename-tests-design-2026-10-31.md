# P6-1: design of dcfs's own rename tests

Step P6-1d, 2026-10-31. Status: reviewed (DeepSeek's findings folded in)
and ruled (Main's rulings on Q1-Q8, 2026-10-31, in section 6); S1 builds
on it. Q2 stays open for russ. The first slice of the P6 trial
(`docs/plan/followups.tsv` F297). Written under
[design from the intent](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/design-from-intent.md) and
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
compares. It runs on ext4, xfs and btrfs (`qemu_test_matrix`,
`test/qemu/qemu_test.bzl:345-368`: `rename_test_ext4`, `_xfs`, `_btrfs`),
with the same expected values on each. Failed renames covered: one
(EEXIST). No concurrency.

pjdfstest's `rename/` directory runs through dcfs as the shard `rename`
(`test/qemu/guest/pjdfstest_rename.sh:4`, `test/qemu/BUILD.bazel:1260-1267`;
the suite is `third_party/pjdfstest/`). It is the errno coverage that
exists (ENAMETOOLONG, ENOENT, ENOTDIR, EISDIR, ELOOP, EPERM for sticky and
flags, EXDEV, EINVAL into a subdirectory, EACCES, EROFS, EFAULT, ENOTEMPTY,
ctime updates) **(unverified: by the suite's file names, not its text,
which the brief kept out of reach)**. Its oracle is pjdfstest's expected
values for a POSIX filesystem, not the backing's.

Two differential suites already reach rename. SibylFS
(`//test/qemu:sibylfs_test`, `test/qemu/BUILD.bazel:1290-1345`) runs each
script in a new directory of the dcfs mount and of the backing directly,
and fails a script its 2015 model accepts on the backing and rejects
through dcfs (`test/qemu/guest/sibylfs.sh:9-17`); its oracle is the
model's acceptance, not equality with the backing, and the gated targets
run the 51 hand-written scripts and a 1/40 sample (the generated
`rename___*` scripts are among the 21,018 **(unverified how many the
sample reaches)**). xfstests runs through dcfs per filesystem; its
renameat2 tests `generic/023-025` are not in the notrun lists
**(unverified that they run in a gated shard)**, `generic/736` is in
`xfstests.slow:42`, and `generic/078` (RENAME_WHITEOUT) is notrun on all
three: "kernel doesn't support renameatN syscall"
(`test/qemu/guest/xfstests.ext4.notrun:53`), which is dcfs's EINVAL for
WHITEOUT (section 2) hiding a test.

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

**Headline.** About 14 guest cases, the pjdfstest `rename/` shard, the
SibylFS and xfstests scripts that rename, 5 crash scenarios and about 20
unit cases. Gaps: no exact differential oracle of dcfs's own for rename
(the matrix runs one set of hand-written values on three filesystems;
SibylFS checks model acceptance, not equality); one
failed-rename errno of dcfs's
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
(`AGENTS.md`, "Test first"; [style 2](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/test-first.md)).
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

The contract is the backing's. Its sources: the `rename(2)` man page
(man-pages 6.19, 2026-02-08, DESCRIPTION and ERRORS); POSIX.1-2024
`rename()` (DESCRIPTION, RETURN VALUE, ERRORS,
<https://pubs.opengroup.org/onlinepubs/9799919799/functions/rename.html>);
Linux v7.3-rc7 `fs/namei.c` (`filename_renameat2` `:6276-6369`,
`__start_renaming` `:4100-4139`, `vfs_rename` `:6105-6273`,
`may_delete_dentry` `:3701-3742`); `fs/fuse/dir.c` (`fuse_rename_common`
and `fuse_rename2`, `:1260-1338`); dcfs's own path
(`dcfs/dir_cache_fs.cc:1348-1540`, `dcfs/backing.cc:2152-2163`).

The three properties russ's ruling names, in the sources' words:

- **Observer atomicity.** Man page: "If newpath already exists, it will
  be atomically replaced, so that there is no point at which another
  process attempting to access newpath will find it missing." POSIX: "a
  directory entry named new shall remain visible to other threads
  throughout the renaming operation and refer either to the file referred
  to by new or old before the operation began." The man page allows "a
  window in which both oldpath and newpath refer to the file being
  renamed"; POSIX does not forbid it. So an observer may see
  `<<s, s>>` (both names, one file) but never `<<s, NoObj>>` with `m`
  missing where it existed, and never a third object.
- **Error atomicity.** POSIX RETURN VALUE: on failure "neither the file
  named by old nor the file named by new shall be changed or created";
  "If the rename() function fails for any reason other than [EIO], any
  file named by new shall be unaffected." Man page: "If newpath exists but
  the operation fails for some reason, rename() guarantees to leave an
  instance of newpath in place."
- **Crash atomicity.** No source states it for the backing beyond "atomic";
  dcfs's rule is `docs/design.md:183-196` (ours must be atomic if the
  backing's is) and CrashSafe's "served equals backing after recovery".
  For a journalling backing the backing after a crash holds the old or the
  new pair; dcfs must serve exactly what the backing holds, never a mix of
  its cache and the backing's.

Who answers an errno decides how a test reaches it. Three answerers:

1. **The VFS, before FUSE**, from the dentries and attributes dcfs served:
   flags and their combinations (`namei.c:6288-6293`), EXDEV between
   mounts (`:6306-6308`), EBUSY for `.`/`..` and mountpoints (`:6310-6312`,
   `:6204-6206`), EEXIST for NOREPLACE over a positive dentry (`:4132-4134`),
   EINVAL and ENOTEMPTY for an ancestor (`:4119-4130`), ENOTDIR for trailing
   slashes (`:6334-6348`), EISDIR/ENOTDIR by the dentries' types and EPERM
   for sticky (`may_delete_dentry`, `:3732-3742`, `__check_sticky`
   `:3674`), and EACCES by mode bits, since dcfs requires
   `default_permissions` (`docs/design.md:2815-2824`). These are right only
   if dcfs's served attributes and entries are: a stale cache gives the VFS
   a wrong answer to give. So they are dcfs requirements, and a
   differential test catches them; a hand-written expected value does too,
   but only where every filesystem of the matrix gives that one value.
2. **dcfs itself**: ENOENT from the cached resolve, no backing call
   (`dir_cache_fs.cc:1383`); EINVAL for `RENAME_WHITEOUT` and unknown flags
   (`:1354`), though FUSE passes WHITEOUT through (`fs/fuse/dir.c:1319-1329`)
   and ext4, XFS and btrfs support it with CAP_MKNOD (man page,
   RENAME_WHITEOUT), a divergence recorded only in the code; EXDEV and
   EOPNOTSUPP at a stub or boundary (`:1359-1362`, `rename.sh:440-458`);
   ENOENT for EXCHANGE with no `newpath` (`:1403`); ESTALE (`:1365`);
   EINTR at the interruption point (`:1423`); the same-inode no-op
   (`:1407`) is also the VFS's (`namei.c:6121-6122`) for one dentry, but
   two hard links are two inodes to the VFS only if dcfs served different
   node ids **(unverified which it does)**.
3. **The backing**, as the caller (`backing.cc:2152-2163`,
   `AsCaller(caller)` and `Renameat2`): EACCES and EPERM again (the
   backing's own check), EDQUOT, ENOSPC, EMLINK (FUSE has no `s_max_links`,
   so `namei.c:6208` never fires), ENOTEMPTY or EEXIST over a non-empty
   directory, EROFS, EINVAL where the backing lacks a flag, ENAMETOOLONG
   past what dcfs checks (`docs/design.md:150-166`). The failure path ends
   the mutation and re-resolves (`dir_cache_fs.cc:1444-1449`).

Requirements (R1-R16; Appendix A has the source, today's behavior and
status of each, and one row per errno):

- **R1** success: the names move as the backing's do (same dir, across
  dirs, over a file, over an empty directory, a directory with children),
  and the cache then holds the backing's state.
- **R2** two names of one file (hard links): success and no change
  (man page, POSIX "perform no other action").
- **R3** observer atomicity, as above, with concurrent lookups and
  readdirs of both names (and opens, in T2; the model has no file opens)
  (the brief's change 2: not relying on the kernel's `lock_rename`).
- **R4** error atomicity, as above, for every errno of R5.
- **R5** errno exactness: dcfs replies the errno the backing gives for the
  same call on the same tree, in every case of Appendix A.
- **R6** flags: NOREPLACE, EXCHANGE (including a file with a directory
  and across directories), WHITEOUT as the backing answers it.
- **R7** crash atomicity, at each step of the protocol, including a cut
  between the backing rename and phase 3.
- **R8** a rename racing another rename, an unlink or a create in the same
  directories replies the backing's answer, never EAGAIN, and terminates
  (`docs/design.md:194-196`; russ's retry ruling, `docs/plan/log.md:2637-2646`:
  "unbounded optimistic retries with a model liveness property").
- **R9** a rename of, or over, an open file: open handles keep reading the
  right object; the replaced object's row lives until its last release.
- **R10** a directory with cached children: the subtree and `..` follow.
- **R11** a replaced file with other links: its other names and `nlink`.
- **R12** EXCHANGE of a file and a directory: both types, both `..`.
- **R13** negative entries and completeness: after the rename the old name
  is a negative entry and both directories stay complete, so the next
  lookup of either name and the next readdir read nothing from the backing.
- **R14** non-UTF-8 and other unusual bytes in names (`docs/design.md:150-166`).
- **R15** attributes after rename: the source's ctime, both parents'
  mtime, ctime and `nlink` (a directory moved between parents), as the
  backing's (`fs/fuse/dir.c:1281-1294` updates ctime and invalidates
  the parents).
- **R16** names at and over the limit: NAME_MAX and dcfs's own limits.

## 3. Properties and the model

### 3.1 What dcfs relies on today, and what the model must establish

dcfs is single-threaded and does not ask for `FUSE_CAP_PARALLEL_DIROPS`
(`docs/design.md:1837-1846`); it has no mutex and no per-directory lock
(no `absl::Mutex` or `std::mutex` in `dcfs/`). Its concurrency mechanisms
are the protocol's own: `BeginMutation` registers the names in flight
(`dcfs/metadata_cache.cc:1329-1354`; for rename `BeginRename`, `:1377-1391`:
both names unknown, the four attributes unknown, a durable dirty row);
`Mutation::Owns` lets phase 3 write only what no other mutation touched;
the fill guards (`CanFill`, `BeginFill`, `FillSnapshot`, `:1198-1222`)
refuse a fill whose snapshot a mutation overlapped. Rename's phase 1 does
not verify its resolution: since 24.11 (`90811fa1`) it relies on the
kernel's `lock_rename` (`dir_cache_fs.cc:1369-1377`), and the invariant
checker aborts if the entries changed between the resolve and phase 1
(`no-phase-1-refusal`, `dir_cache_fs_test.cc:6122-6210`).

What the kernel serializes, even with `PARALLEL_DIROPS`: a slow lookup
takes the directory's `i_rwsem` shared (`fs/namei.c:1935`), and rename
holds it exclusive, so a lookup or readdir of D waits for a rename in D;
`PARALLEL_DIROPS` only drops FUSE's own per-directory mutex around lookup
and readdir (`fs/fuse/inode.c:588-592`, `dir.c:632`, `readdir.c:399`).
What it does not serialize: a rename of D itself within its parent (the
model's `drename`, `formal/dcfs.tla:85-93`), lookups inside a directory a
rename moves (its `..` changes under no lock of its own), the fill
guards' prune, and whatever a multi-threaded dcfs does on its own threads.
russ's change 2 rules out leaning on the first part either: the model
must show the protocol correct with `KernelDirLock = FALSE`, where any
lookup, readdir and rename of D interleaves with every step of another.
The serialized configuration stays, as the check of today's code.

Today's model under `KernelDirLock = FALSE` replies `EAGAIN` when phase 1
finds its resolution stale (`R1`, `dcfs.tla:1097-1105`; unlink's `U1`,
`:1038-1049`, the same), which `ReplyObservable` admits for a request
without effect (`:2551-2569`) and `docs/design.md:194-196` forbids. russ's
ruling on retries is already recorded: "unbounded optimistic retries with
a model liveness property" (`docs/plan/log.md:2637-2646`). The model slice
does that.

`docs/design.md:194-196` names two mechanisms, "waiting or ... retrying
without bound". The model abstracts the mechanism: its retry is "go back
and resolve again until phase 1 verifies", and a mutex or a wait that
blocks the conflicting request until the resolution can no longer go
stale is an acceptable implementation of the same loop. Which one is
decided in the multi-threaded code (Main's ruling Q6; follow-up row (i),
Appendix C), not here; either must satisfy the same properties.

### 3.2 Model slice M1 (within D)

Changes to `formal/dcfs.tla`, all inside rename's actions (no new
variable; two slot fields, one errno):

- **Flags.** A slot field `fl \in {"none", "noreplace", "exchange"}`,
  chosen at `Arrive` (`:1798`). `R0` keeps the destination it resolves in a
  new field `dst`. `EXCHANGE` with `dst = NoObj` replies ENOENT before
  phase 1 (`dir_cache_fs.cc:1403`). `RSys`: `noreplace` over a present
  `m` fails EEXIST with no change; `exchange` swaps
  `names[n]` and `names[m]`; `none` as today. `R3` for `exchange` writes
  `dent[n] = r.dst`, `dent[m] = r.src`. WHITEOUT stays out of the model:
  dcfs's EINVAL for it is an open divergence, russ's question (Q2), neither
  fixed nor blessed here.
- **An abstract refusal.** `RSys` may also fail with a new errno
  `"EREFUSED"` and change nothing: it stands for every backing errno the
  model does not distinguish (EACCES, EPERM, ENOTEMPTY, ENOSPC, EDQUOT,
  EXDEV, EROFS, ...). Errnos (`:195`) gains it; the failure path
  (`Fail`, `RFail2`) is today's.
- **Retry, not EAGAIN.** `R1` without `Phase1Verifies` goes back to the
  resolve (`pc = "LK"`, `cont = "R0"`) instead of replying, and so does
  unlink's `U1` (`:1038-1049`), which has the same EAGAIN (Q3). The
  request first waits (a new pc, `R_wait` and `U_wait`, whose step is
  enabled once no change of D's entries is in flight), then resolves
  again with a fresh snapshot. A bare loop would keep the daemon's one
  thread (`running`, `dcfs.tla:556-571`) and starve the mutation it waits
  for, and weak fairness could not force that mutation on (it is not
  continuously enabled), so the wait is what makes `RenameReplies` hold.
  The code has no such path (it relies on the lock), so this is the
  protocol a multi-threaded dcfs must implement, by a retry or a wait
  (3.1); trace validation cannot check it (3.4). `Refused` (`:2598`)
  becomes "phase 1 does not verify" (the step to the wait, or to EAGAIN),
  so that `RefusedOnlyForAnOverlap` and `NotRefusedUnderTheLock` keep
  their meaning.
- **Phase 3 failure** (Q4): `R3` may fail its commit, gated by the
  existing `Phase3CanFail` (`formal/README.md:316-323`), so `rename.sh`'s
  `phase3-failure-still-succeeds` (`:529`) becomes a model case: the reply
  stays 0 and the names stay unknown.

New properties, each stated for rename by name even where a general one
implies it (as `CrashRefines` is stated though `CrashSafe` implies it,
`dcfs.tla:2443-2456`):

- **`RenameObservedAtomic`** (action property): at a rename's own syscall
  step, `Observed`'s names (`:2434`) change exactly as the backing's
  `renameat2` changes them: `[o EXCEPT ![m] = o[n], ![n] = NoObj]`, the
  swap for `exchange`, nothing on failure, and no other name; at any other
  step of an in-flight rename, `Observed(·).names[n]` and `[m]` change only
  at another request's syscall. The second half is `EffectAtSyscall`
  (`:2497`) restricted; the first is new: no partial rename is ever
  visible, and `m` is never missing where it existed. The model takes the
  backing's `renameat2` as one atomic step, as given; what the property
  checks is that dcfs's own bookkeeping (phase 1's unknown marks, phase
  3's writes) never exposes a partial state on top of it.
- **`RenameErrorAtomic`** (action property): from a rename's failed
  syscall to its reply, `Observed` agrees with the backing on `n` and `m`
  (which the failed syscall left as they were), and the reply is the
  syscall's errno.
- **`RenameCrashAtomic`** (invariant): stated as `CrashRefines` is
  (`:2456-2459`), restricted to the names rename changes: for every
  database state a power loss may leave (`s \in dbOpts`) and every backing
  state (`t \in MetaCrash`),
  `Observed(RecoverDirty(s), t).names = t.names`. `MetaCrash` is the backing regime's own old-or-new; dcfs
  serves exactly what the backing was left with, never a mix. (Equality,
  not membership in `MetaCrash`'s names: membership would accept the old
  pair served after the backing kept the rename.)
- **`RenameNeverRefused`** (action property): no rename's reply is
  EAGAIN; its unlink twin `UnlinkNeverRefused` (Q3). Checked on the reply
  step, not as an invariant over the reply ghost: the VIEW merges idle
  slots that differ only in their reply (`formal/MC.tla:82-89`), so an
  invariant on an idle slot's `rep` could miss the violation.
- **`RenameReplies`** (liveness): every rename that arrives replies,
  under weak fairness of the request steps and the `MaxMutations` bound
  (the conflicting renames are finite, so a retry eventually verifies).

### 3.3 Configurations, size and known-bug cells

| Config | KernelDirLock | Requests | Crashes | Checks | States, time (estimate) |
|---|---|---|---|---|---|
| `MC_rename_nolock.cfg` (main) | FALSE | lookup, readdir, rename (all flags) | 0 | the four safety properties above, `CacheNeverWrong`, `ReplyObservable`, `EffectAtSyscall` | 0.3-1.5 M; 2-7 min; medium, timeout long |
| `MC_rename.cfg` (today's code) | TRUE | lookup, readdir, rename, sync | 1 | the four safety ones, `CrashSafe`, `NotRefusedUnderTheLock` | 0.2-1 M; 1-5 min; medium |
| `MC_rename_liveness.cfg` | FALSE | lookup, rename | 0 | `RenameReplies`, only here (a temporal property: no VIEW) | 50-250 k; under 2 min |

The estimates scale from `nolock_small_test` (212,726 states, 58 s at load
7-14; 350,330 while phase 1 retried: `formal/BUILD.bazel:54-58`) and
`MC_liveness` (244,552, 122 s, `:28-30`), times three for the flags and
less for leaving out create and unlink. They are **(unverified)**: the
slice measures them and sizes the targets from the measurement (F304). If
the main configuration passes 10 min, `Procs` drops to 2 renames and 1
observer; it never drops an interleaving the properties need.

Known-bug cells (`formal/known_bugs/`, registered in `KNOWN_BUGS`,
`formal/BUILD.bazel:401-474`; each cfg lists only the property it
expects to break, so TLC stops there):

| Cell | The deliberate break | Config | Expected string |
|---|---|---|---|
| `rename_drops_dst_early` | phase 1 marks `m` Absent, not unknown | rename_nolock | `Action property RenameObservedAtomic is violated` |
| `rename_keeps_src_known` | phase 1 leaves `n`'s entry known | rename_nolock | `Action property RenameObservedAtomic is violated` |
| `rename_phase3_before_syscall` | phase 3's writes at phase 1, never undone | rename_nolock | `Action property RenameErrorAtomic is violated` |
| `rename_reply_eagain` | today's `R1` (EAGAIN) | rename_nolock | `Action property RenameNeverRefused is violated` |
| `rename_no_retry_progress` | the retry re-resolves with the stale snapshot | rename_liveness | `Temporal properties were violated` |
| `rename_phase1_not_durable` | `BugPhase1NotDurable` (`dcfs.tla:889`) | rename | `Invariant RenameCrashAtomic is violated` |
| `rename_sync_clears_dirty` | `BugSyncIgnoresMutations` (`:1187`) | rename | `Invariant RenameCrashAtomic is violated` |
| `rename_stale_source` (exists) | `BugRenameStaleSource` | rename_nolock too | `Invariant CacheNeverWrong is violated` (unchanged) |
| `unlink_reply_eagain` | today's `U1` (EAGAIN, Q3) | nolock_small | `Action property UnlinkNeverRefused is violated` |

Each new property also gets a TLA mutation run (`tools/mutation`, TLA
mode: `drop-guard`, `drop-step`, `swap-step` over the rename actions):
every survivor is a property hole or an equivalent mutant, explained in
the slice's report.

**As built in S1 (2026-11-01; the mutation run's evidence is
`docs/plan/notes/p6-s1-evidence-2026-11-01.md`).** The table above gains
three cells and one configuration, because the mutation run found
survivors that no cell killed:

| Cell or config | What it adds | Check |
|---|---|---|
| `rename_stale_source_observed` | `rename_stale_source` again, in `MC_rename_nolock.cfg`'s bounds | `RenameObservedAtomic` alone (its second conjunct: a rename's own names change only at a syscall) |
| `rename_reply_ok_after_failure` | `FailedReply <- FailedReplyOK` in the same bounds | `RenameErrorAtomic` alone (its reply conjunct) |
| `phase1_reads_every_guard_event_eagain` | the existing cell with `Phase1Refusal <- ReplyEagain` | `NotRefusedUnderTheLock` (`Refused`'s EAGAIN disjunct) |
| `MC_rename_fail_liveness.cfg` (`rename_fail_liveness_test`, medium) | `MC_rename_liveness`'s bounds with creates and `RENAME_NOREPLACE` only, so that a renameat2 fails with `EEXIST` | `RenameReplies` where a syscall fails (121,215 states, 42-44 s) |

Where S1 differs from the text above: the sizes are measured, not
estimated (3.3's table: `rename_nolock_test` 347,583 states, 69-88 s;
`rename_test` 208,736, 35-44 s; `rename_liveness_test` 15,556, 12-15 s;
the figures are in `formal/README.md`); `MC_rename_liveness.cfg` has no
failing syscall and no flags (an exchange, or a rename alone, cannot make
a renameat2 fail: a verifying phase 1 excludes every other change of D's
names, and the initial state has one name; the new configuration adds the
create that gives a second); and the mutation run left 18 survivors that
no cell or property distinguishes (seven of them the backing's renameat2
outcomes and its version stamp, which the model's properties take as
given; the deciding review's extra killers — the two coverage tests and
the rename trace test — took five of the first round's 22, three by the
trace test's replay of the recorded events, and three more are
equivalent dead writes), listed in the evidence note with the class of
each, not hidden.

### 3.4 Trace validation against the code

`dcfs/testonly/trace_recorder.cc:189-200` cuts a rename with flags or onto
itself (`rename-flags`) and across directories; `:509`, `:705` cut a failed
syscall (`failed`). M1 changes:

- `trace_recorder.cc` maps `RENAME_NOREPLACE` and `RENAME_EXCHANGE` to the
  model's `fl` (the request event already carries `flags`,
  `dcfs/protocol_events.h:241`) and keeps the cut for WHITEOUT and for
  `n = m`.
- `Trace.tla`'s `T_RenameSyscall` (`formal/Trace.tla:471-544`) accepts the
  three outcomes and maps any errno but ENOENT and EEXIST to `"EREFUSED"`;
  `T_RenamePhase3` takes the exchange's writes. No new protocol event: the
  syscall's errno is in `MutationSyscall` (`protocol_events.h:570`) and the
  destination in `NameResolved` (`:591`) **(unverified that both carry
  what the projection needs; the slice confirms or adds the field)**.
- `//test/qemu:trace_rename_test` drops `rename-flags` and `failed` from
  its cuts (`test/qemu/BUILD.bazel:1879`) once the traces pass;
  `cross-directory-rename`, `link`, `dir-itself` and `boundary` stay until
  M2.
- A code-side fault for rename, like unlink's `phase3_before_syscall`
  (`dcfs/testonly/BUILD.bazel:342-361`): a `--wrap` that runs rename's
  phase 3 before its syscall, which `dir_cache_fs_trace_test` must reject.
  It shows the trace check can see the break the model cell describes.

The retry has no code to trace: the registry comment of the
`dcfs_protocol` row (`tools/repo_shape_models.txt:79-81`) and the
comment of `MC_rename_nolock.cfg` say so, and that it is a requirement
on the multi-threaded code (follow-up row (i), Appendix C).

### 3.5 Model slice M2 (two directories), the trial's last slice

A second directory E, `drename` generalized to a rename between D and E,
and the cross-directory cases of R1, R6 (exchange across directories),
R10 (`..`), R12 and R15. It multiplies the state space by the second
directory's names; a first estimate is the large tier. It is in this
trial, as its last slice, S7 (Main's ruling Q1), so the cut
`cross-directory-rename` has a plan.

## 4. Test design: the tests that fail first

Every test names the model cell or property it checks in the code
(Appendix B). The tests that fail on today's code are few, and named:
the model's `RenameNeverRefused` under `KernelDirLock = FALSE` (today's
`R1` replies EAGAIN; `UnlinkNeverRefused` likewise for `U1`). The
differential test's WHITEOUT case (dcfs EINVAL, the backing success) is
an open divergence, russ's question (Q2): T1 lists it as such, neither
expected nor red, until he rules. Every other test passes today if dcfs
is right, so its red
is shown the other way: the test fails against a one-line mutation of
dcfs (the `tools/mutation` form,
`SURVIVOR dcfs/<file>:<line> in <fn>: <op>: <diff>`, run on the test's
target), and the slice's report quotes that failure. A test no mutation
of the rename path makes fail is not added.

**The differential oracle.** The SibylFS precedent
(`guest/sibylfs.sh:9-17`): each case builds the same fixture twice, in a
new directory of the dcfs mount and in a new directory of the backing
filesystem that dcfs has never been asked about, runs the same
`testutil` `renameat2` call (with explicit flags, `rename.sh:30-33`) on
both, and compares: the errno; for each name of the fixture its type,
mode, `nlink`, size and which fixture object it is (inode numbers differ
between the two trees, so the comparison is of the relation "`m` now names
what `n` named"); each parent's listing; and the order relations of
ctime and mtime (changed or not, never the values). Then the caches are
dropped and the dcfs side is checked again with zero sectors read
(`check_cold`, `rename.sh:90-105`): what dcfs learned at phase 3 or
re-resolved after a failure is what the backing holds. The matrix is
`qemu_test_matrix`'s ext4, xfs and btrfs (`qemu_test.bzl:356`); a case
whose native answer differs between filesystems is still one case, since
the oracle is each filesystem's own answer.

The tests (Appendix B lists each with its requirements, size and
mutation):

- **T1 `rename_diff_test`** (`test/qemu/guest/rename_diff.sh`, a
  `qemu_test_matrix` like `rename_test`, `test/qemu/BUILD.bazel:1115-1125`).
  One case per row of Appendix A that a guest can reach as root or as a
  second user (`adduser`, as `sibylfs.sh:31` does): R1's five shapes, R2
  hard links, R4 and R5's EACCES, EPERM (sticky), EBUSY (a mountpoint),
  EEXIST (NOREPLACE), EINVAL (ancestor, flag combinations), EISDIR,
  ENOTDIR (and trailing slashes), ENOTEMPTY, ENOENT, ENAMETOOLONG, ELOOP,
  EROFS (a read-only bind mount of the backing and of dcfs); R6's three
  flags; R11 (the replaced file has a second link); R12 (EXCHANGE of a file
  and a directory, both `..` checked); R14 (names with bytes 0x80-0xff and
  invalid UTF-8); R15; R16 (NAME_MAX exactly and one over). Size: small on
  ext4 (target under 60 s), medium on the others, from the measured run
  (F304). Model cells: `RenameErrorAtomic` (each failed case: the names
  unchanged and re-resolved, zero reads after), `RenameObservedAtomic`'s
  shape half (each success: the move or the swap, nothing else).
- **T2 `rename_observer_test`** (`guest/rename_observer.sh`, matrix).
  One writer renames `a` over `b` and back a fixed number of times (not
  for a time); two observers `stat`, `open` and list `b` a fixed number
  of times each, and drop the dentry cache every k-th round so their
  lookups reach dcfs. The writer and observers run the same counts on the
  native twin first; the pass condition is zero ENOENT and zero foreign
  inode for `b` through dcfs, and the native run's zero too (else the
  fixture is wrong and the test fails as broken). Counts, not time, so
  the test is load-agnostic; size small to medium, measured. Model cell:
  `RenameObservedAtomic`; it is the code-side check the model's no-lock
  configuration cannot have until dcfs is multi-threaded, and it becomes
  that test's regression guard then. S5 quotes the killed mutation's
  failing output as the observer's own (an ENOENT or a foreign inode
  seen by an observer), not the writer's. The moved-directory phase (a
  directory X moved between D and E while observers look up names inside
  X, the case the kernel does not serialize today, 3.1) is not added: no
  rename-path mutation kills it today (Main's ruling Q5); follow-up row
  (i) adds it when threads land and a mutation can kill it.
- **T3 crash cases** in `guest/fault_ace.sh` and `guest/fault_power.sh`:
  EXCHANGE (file with file, file with directory) and the cross-directory
  rename of a directory with children, each with a power cut at the held
  phase 2 (as `frozen_rename`, `fault_power.sh:271-337`) and after the
  syscall before phase 3 **(unverified that a hold point exists there;
  if not, the slice adds a test-only hold like phase 2's)**. Oracle:
  after recovery, `/mnt` equals `/src` for every name of the fixture
  (stat and listing), the existing "served equals backing" check. Medium,
  matching the existing fault targets. Model cell: `RenameCrashAtomic`.
- **T4 unit cases** in `dcfs/dir_cache_fs_test.cc` (`qemu_cc_test`): the
  failure path of every dcfs-own errno (`:1354`, `:1359-1365`, `:1383`,
  `:1403`, `:1423`) leaves the cache's entries for both names equal to the
  backing's, with the backing-read counters at zero afterwards; a backing
  refusal (EACCES as a second uid) does the same through
  `ReresolveAfterFailure` (`:1518`). Small. Model cell:
  `RenameErrorAtomic`.
- **T5 the model slice's targets** (section 3.3): `rename_nolock_test`,
  `rename_test` (the model's), `rename_liveness_test` and the known-bug
  targets. Red first: the main configuration fails `RenameNeverRefused`
  on today's `dcfs.tla`; the slice shows that output, then the retry.
- **T6 trace**: `trace_rename_test` without the `rename-flags` and
  `failed` cuts, and `dir_cache_fs_trace_rename_phase3_early_test`, which
  must fail (the code-side counterpart of `rename_phase3_before_syscall`,
  3.4).

Coverage evidence: the slice reports the line and branch coverage of
`dir_cache_fs.cc:1348-1540` and `metadata_cache.cc:1377-1391` from the
coverage gate before and after (the baseline only rises; [style
2](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/never-lower-coverage.md)), and names any rename line
still uncovered with why.

## 5. Environment and incident history

From `git log` and `docs/plan/log.md` (Grep for "rename"). Each has a
test of this design or the reason it needs none.

| Incident | What happened | This design |
|---|---|---|
| R4, `rename_stale_source` (`4f0a8fef`, 2026-10-05; `log.md:333`) | phase 3 linked a source resolved before phase 1, which another rename had moved | the known bug stays, and runs under `MC_rename_nolock` too (3.3); the code side is the `no-phase-1-refusal` checker |
| The rename gap and the waiting retry (`log.md:407-418`) | `RemoveChild` had the rename gap; rename's bounded retry could not wait | russ's ruling, "unbounded optimistic retries with a model liveness property" (`log.md:2637-2646`): M1's retry and `RenameReplies` |
| 24.11 (`90811fa1`, `febcfb1a`, 2026-10-25) | the code's retry removed (the kernel's lock); the model's phase 1 kept EAGAIN without the lock | `RenameNeverRefused` fails on it: T5's red-first case |
| `rename_test_xfs` flake (`log.md:240-255`, `ded46420`) | xfs's deferred inode inactivation read sectors during `check_cold` | T1 reuses `check_cold` and its inodegc quiesce, not a copy |
| Traced rename flake (`log.md:458-463`) | `rename.sh`'s zero-read windows were fragile under tracing load | T1 and T2 use counts and quiesced checks, never a time window; T2 is not traced |
| Trace cuts (`log.md:496`, `formal/README.md:1331-1335`) | the rename traces end at the first flag, failure, link or cross-directory rename | M1 removes `rename-flags` and `failed`; M2 is for the rest |
| audit-races F7 (`dir_cache_fs.cc:1451-1452`) | a failed phase 3 must still reply 0 | `rename.sh:529` keeps it; M1's `Phase3CanFail` for rename makes it a model case (Q4) |
| A row gone mid-Rename logged ERROR (`log.md:1880`) | `LogPhase3Failure`'s NotFound exclusion | T2 fails on any ERROR line in dcfs's log (the concurrent case is where it would recur) |
| `generic/078` notrun (`xfstests.*.notrun:53`) | xfstests reads dcfs's WHITEOUT EINVAL as a kernel without renameat2 | T1 lists the WHITEOUT divergence, open; Q2 is russ's (follow-up row (ii)) |
| Per-rename fsync and invalidation cost (`log.md:1535`, `:3116-3117`; `xfstests.slow:42`) | rename is slow (`generic/736` 38x native) | performance, not this trial; T2's counts are sized from a measured run so its size band holds |
| pjdfstest sharding (`log.md:505-506`) | the `rename/` shard alone is 90-150 s | unchanged; T1 repeats some of its errno cases on purpose, against the backing instead of fixed values, at a cost of seconds |

## 6. Slices, order and open questions

Each slice is one merge, reviewed alone; nothing merges red. Runtimes are
estimates until the slice measures them (F304).

| Slice | Content | Shows red by | Added test time (estimate) |
|---|---|---|---|
| S1 model M1 | 3.2-3.3: flags, refusal, retry (rename's and unlink's), rename's `Phase3CanFail`, the five properties and `UnlinkNeverRefused`, three configs, the known-bug cells, `formal/README.md` rows, the `dcfs_protocol` row of `tools/repo_shape_models.txt` checked (its comment says the retry has no code to trace), a TLA mutation run | `RenameNeverRefused` on today's `R1`, `UnlinkNeverRefused` on today's `U1`; each cell's string | 3 medium TLC targets (about 5-15 min of CPU together) and 8 known-bug targets (each stops at its violation) |
| S2 trace | 3.4: `trace_recorder.cc`, `Trace.tla`, the two cuts dropped, the rename `--wrap` fault | the fault target fails as expected; a trace with a flag now replays past it | `trace_rename_test` grows by the traces' new length (measured); one small target |
| S3 T4 and T1 errnos | `dir_cache_fs_test.cc` cases; `rename_diff.sh` with the errno cases | the killed mutations of Appendix B | unit cases under a second; 3 matrix targets, about 30-60 s each |
| S4 T1 shapes | flags, hard links, names, attributes in `rename_diff.sh` | WHITEOUT (if Q2 says bug); killed mutations | about 20-40 s per filesystem |
| S5 T2 observer | `rename_observer.sh` | killed mutation (`:1468`) | 3 matrix targets, sized from a measured run |
| S6a T3 crash, directory move | the cross-directory move of a directory with children, cut before and after the backing rename (hold hooks, `FaultDisk`); the cases of S6c are not in it (F785) | `RenameCrashAtomic`'s mutation (durability): `BeginMutation` committing at `kNormal` | small, about 4 s in the guest |
| S6c T3 crash, EXCHANGE | the EXCHANGE pairs (file/file, file/dir) on the same hooks (F785) | a mutation each | like S6a |
| S6b full disks | ENOSPC and EDQUOT from the backing (a small backing disk, quotas) and the cache database full during phase 1, in T1's form (Q7) | the killed mutations of its cases; what dcfs replies for a full database is measured first | sized from a measured run |
| S7 model M2 | 3.5 | its own cells | large tier |

Order: S1, then S2 (it follows S1's actions); S3-S6 after S1, since each
test names S1's cells; S6b after S6a; S7 last, in this trial (Q1).

Tiers (Q8): every target is measured alone on each of ext4, xfs and
btrfs and put in the band its slowest run fits with a 1.5x guard
(F304): small under 60 s, medium under 300 s, large under 900 s,
enormous under 3600 s. A filesystem is not moved a tier up for being
slow; its target gets the tier its measured time needs.

What the trial shows russ, per slice: the red-first output or the killed
mutation's failing output, quoted; the mutation survivors with an
explanation each; the coverage of the rename lines before and after; the
measured runtimes and the size each target got; and every bug found, as a
`docs/plan/followups.tsv` row, unfixed until he rules. At the end:
Appendix A with every row covered or explained, no test weakened, nothing
regressed.

The questions, with Main's rulings (2026-10-31); Q2 stays russ's:

- **Q1** Is M2 (two directories: cross-directory renames in the model)
  part of this trial, or a later slice? *Ruled: in the trial, the last
  slice, S7.*
- **Q2** `RENAME_WHITEOUT`: dcfs replies EINVAL (`dir_cache_fs.cc:1354`)
  where FUSE passes it (`fs/fuse/dir.c:1319-1329`) and the backing
  supports it; `generic/078` is notrun because of it. Intended divergence
  (then design.md says so and T1 lists it as expected) or a bug (then T1's
  case is red until a fix slice)? *Open, russ's: the note and T1 list it
  as an open divergence; nothing is fixed or blessed (follow-up row (ii),
  Appendix C).*
- **Q3** The model's unlink has the same EAGAIN without the lock (`U1`).
  Fix it in S1 with the same retry, or leave it to its own slice?
  *Ruled: in S1, the same retry.*
- **Q4** Model phase 3's failed commit for rename (`Phase3CanFail`) in S1,
  or not? *Ruled: in S1.*
- **Q5** T2's moved-directory case has no rename-path mutation that kills
  it today (3.1, Appendix B). Keep it as the guard for multi-threaded
  dcfs, or drop it under "a test no mutation makes fail is not added"?
  *Ruled: not added; recorded in follow-up row (i).*
- **Q6** The no-lock retry has no code (dcfs relies on the kernel's lock).
  Is a follow-up row "multi-threaded dcfs must implement M1's retry" the
  right home, or should the code get it now (a product change, outside
  this trial)? *Ruled: a product change, not in the trial; follow-up row
  (i). A wait (a mutex) is an acceptable implementation of the same loop
  (3.1).*
- **Q7** ENOSPC, EDQUOT, and the cache database full during phase 1 (what
  dcfs replies is **unverified**): in T1, with a small backing disk and
  quotas, or a later slice? *Ruled: a slice after S6, S6b.*
- **Q8** The matrix's cost: T1 and T2 on all three filesystems in the
  gated tiers, or ext4 gated and xfs and btrfs one tier up? *Ruled: each
  target tiered by its measured runtime on all three filesystems, in
  F304's bands with a 1.5x guard (above).*

## Appendix A. Requirements table

Status: **covered** (a test asserts it against an oracle), **partial**
(some cases, or a hand-written oracle on one filesystem), **uncovered**.
"pjd" is the pjdfstest `rename/` shard, by file name only (section 0).

| Id | Source | Today's dcfs behavior | Status |
|---|---|---|---|
| R1 | man DESCRIPTION; POSIX DESCRIPTION | phases 1-3, `dir_cache_fs.cc:1413-1476` | partial: `rename.sh:328-488`, hand-written values |
| R2 | man "does nothing"; POSIX "no other action" | `same_inode`, `:1407` | partial: pjd only **(unverified)** |
| R3 | man "never find it missing"; POSIX "remain visible" | relies on the kernel's `lock_rename` (`:1369-1377`) and phase 1 marking both names unknown | uncovered: no concurrent observer; the model's `EffectAtSyscall` covers it implicitly within D, under the lock |
| R4 | POSIX RETURN VALUE; man "leave an instance" | `End` and `ReresolveAfterFailure`, `:1444-1449`, `:1518` | partial: EEXIST only (`rename.sh:368`) and pjd |
| R5 | man ERRORS; POSIX ERRORS | rows below | partial |
| R6 | man RENAME_* | NOREPLACE and EXCHANGE passed through; WHITEOUT EINVAL (`:1354`) | partial: NOREPLACE covered, EXCHANGE files only (`rename.sh:382`), WHITEOUT divergent |
| R7 | design.md:183-196; CrashSafe | durable dirty row in phase 1, recovery re-stats | partial: `fault_power.sh:271-337` (phase 2), `fault_ace.sh:139-142`; no cut between syscall and phase 3 for EXCHANGE or across dirs |
| R8 | design.md:194-196; log.md:2637-2646 | no retry: 24.11 (`90811fa1`) removed it, phase 1 cannot refuse under the lock; the checker aborts if it would (`dir_cache_fs_test.cc:6122-6210`) | uncovered without the lock; the model replies EAGAIN there (`dcfs.tla:1103-1104`) |
| R9 | man (silent); POSIX (silent); Linux keeps the open file | `HoldForRemoval`, `:1432` | partial: unit only, `dir_cache_fs_test.cc:1925-1949`, `:5634` |
| R10 | man "directory ... children" (implied) | only the directory's dentry moves; its subtree hangs off its unchanged id (`:1454-1456`) | covered: `rename.sh:400` |
| R11 | POSIX "file named by new" unlinked | replaced row kept while linked | partial: no case with `nlink > 1` on the replaced file **(unverified)** |
| R12 | man RENAME_EXCHANGE "may be of different types" | passed through | uncovered |
| R13 | design.md (negative entries, completeness) | `SetNegative`, `RefreshAfterRename` (`:1483-1516`) | covered: `check_cold` zero reads, `rename.sh:90-105` |
| R14 | design.md:150-166 | names are bytes | uncovered in a guest |
| R15 | POSIX "shall mark for update"; `fuse/dir.c:1281-1290` | `RefreshAfterRename` re-stats | partial: `listing-matches` (`rename.sh:461`) has no times **(unverified)** |
| R16 | man ENAMETOOLONG; design.md:150-166 | dcfs's checks plus the backing's | partial: pjd |

Errnos (R5). "VFS" means `fs/namei.c` answers from dcfs's served state;
"backing" means passthrough via `AsCaller` (`backing.cc:2152-2163`).

| Errno | Case | Answerer | Today | Status |
|---|---|---|---|---|
| EACCES | no write or search permission | VFS (`default_permissions`), backing | served modes | partial: pjd |
| EBUSY | `.`/`..` final, mountpoint | VFS `:6310`, `:6204` | none needed | partial: pjd; mountpoint uncovered |
| EDQUOT | quota on backing | backing | passthrough | covered on ext4 (`rename_diff_test`, F330) |
| EEXIST | NOREPLACE; non-empty dir (some fs) | VFS `:4132`; backing | passthrough | covered (`rename.sh:368`) |
| EFAULT | a path outside the caller's address space | kernel, copying the path in, before FUSE | none: dcfs never sees the call | partial: pjd; nothing of dcfs's to test |
| EINVAL | ancestor; bad flags; WHITEOUT | VFS `:4119`, `:6288`; dcfs `:1354` | WHITEOUT refused | partial; WHITEOUT an open divergence (Q2) |
| EIO | backing I/O error | backing | passthrough; POSIX's one case where `new` may be affected ("any reason other than [EIO]"), and dcfs's failure-path re-resolve (`:1446-1447`) reads back whatever the backing left | uncovered; impractical without a faulting device; explain, no test |
| EISDIR | file over directory | VFS `:3742`, backing | served types | partial: pjd |
| ELOOP | path resolution | VFS | served symlinks | partial: pjd |
| EMLINK | parent at the link limit | backing only | passthrough | uncovered; impractical (ext4 `dir_nlink`); explain, no test |
| ENAMETOOLONG | component or path | VFS, dcfs, backing | design.md:150-166 | partial: pjd |
| ENOENT | missing old; EXCHANGE missing new | dcfs `:1383`, `:1403`; VFS | cached resolve | partial |
| ENOMEM | kernel memory | kernel | none | impractical; explain, no test |
| ENOSPC | backing full; the cache DB full | backing; dcfs's phase 1 write | passthrough; the DB case ENOSPC, and no rename | covered (`rename_diff_test`, F330) |
| ENOTDIR | directory over file; trailing slash | VFS `:3738`, `:6334-6348` | served types | partial: pjd |
| ENOTEMPTY | over a non-empty dir | backing; VFS `:4128` | passthrough | partial: pjd |
| EPERM | sticky; immutable | VFS `:3732`, backing | served modes | partial: pjd, `backing_test.cc:1525` |
| EROFS | read-only mount or backing | VFS (`mnt_want_write`, `:6319`), backing | passthrough | partial: pjd |
| EXDEV | across mounts; at a stub | VFS `:6306`; dcfs `:1359-1362` | stub EXDEV | covered at a stub (`rename.sh:448`) |
| ENOSYS / EOPNOTSUPP | no RENAME2; boundary | FUSE maps ENOSYS to EINVAL (`fuse/dir.c:1330-1333`); dcfs at a boundary | EOPNOTSUPP | covered at a boundary (`rename.sh:440`) |
| ESTALE, EINTR | dcfs's own | dcfs `:1365`, `:1423` | — | covered: unit tests |

## Appendix B. Test table

Mutations are written in the `tools/mutation` operators; line numbers are
today's (`dcfs/dir_cache_fs.cc` unless named) and the slice re-reads them.
"Killed" is the design's expectation; the slice's report shows the run.

| Test | Requirements | Model cell / property | Oracle | Size (target) | Mutation it must kill |
|---|---|---|---|---|---|
| T1 errnos | R4, R5, R16 | `RenameErrorAtomic` | backing twin, matrix | small ext4, medium xfs/btrfs | `status-return` at `:1448` (`return renamed` replaced by OK) |
| T1 re-resolve | R4, R13 | `RenameErrorAtomic` | zero reads after a failure | as above | `delete-statement` of `ReresolveAfterFailure` (`:1446` or `:1447`) |
| T1 success shapes | R1, R10, R13 | `RenameObservedAtomic` (shape) | backing twin; zero reads | as above | `delete-statement` of `SetNegative` (`:1471`) |
| T1 flags | R6, R12 | `RenameObservedAtomic` (swap) | backing twin | as above | `relational` / `negate` at the EXCHANGE check `:1403` |
| T1 hard links | R2, R11 | — (M1 has none; Q1) | backing twin | as above | `negate` of `same_inode` at `:1407` |
| T1 names | R14, R16 | — | backing twin | as above | `constant` in the name-length check (`docs/design.md:150-166`) **(unverified line)** |
| T1 attributes | R15 | `CacheNeverWrong` (D's attributes) | backing twin, order relations | as above | `delete-statement` of the `RefreshAfterRename` call (`:1478-1479`) |
| T2 same dir | R3, R8 | `RenameObservedAtomic` | zero ENOENT, no foreign inode; native twin zero | small-medium, measured | `negate` at `:1468` (`exchange \|\| same_inode`: the old name linked to the replaced object); S5 quotes the failing output as the observer's |
| T2 moved dir | R3, R10 | `RenameObservedAtomic` | lookups inside X never fail | — | not added (Q5): no mutation kills it today, a moved directory's subtree hanging off its unchanged id (`:1454-1456`); follow-up row (i) |
| T3 exchange crash | R7, R12 | `RenameCrashAtomic` | served = backing after recovery | medium | `enum-swap` of `BeginRename`'s durability (`metadata_cache.cc:1377-1391`, kSync to the async kind) |
| T3 cross-dir crash | R7, R10 | `RenameCrashAtomic` (M2 for the model) | as above | medium | as above |
| T4 dcfs's errnos | R4, R5 | `RenameErrorAtomic` | cache = backing; zero reads | small | `enum-swap` at `:1383` (kNegative / kFound) |
| T5 model | R3, R4, R7, R8 | all of 3.2 | TLC | medium, long | the known-bug cells of 3.3; TLA mutation run |
| T6 trace | R1, R4, R6 | trace refinement | `Trace.tla` | as today | the `--wrap` rename fault (3.4) |

## Appendix C. Follow-up rows, for the clerk

The texts of the two rows this note asks for, for the clerk to file in
`docs/plan/followups.tsv` (this slice does not edit it).

- **(i)**, under the plan step that makes dcfs multi-threaded (the phase
  files number none yet; the nearest mention is Phase 11's "serving
  threads or coroutines", `docs/plan/phases/11-crash-stress-failure-testing.md:145-148`):
  "Multi-threaded dcfs must implement M1's retry (and U1's): an unlink's
  or rename's phase 1 that finds its resolution stale waits or retries,
  without bound, never replies EAGAIN (`formal/dcfs.tla` `R_wait`,
  `U_wait`; `RenameNeverRefused`, `UnlinkNeverRefused`, `RenameReplies`;
  `docs/design.md:194-196`); a mutex is an acceptable implementation of
  the same loop. Also add the moved-directory observer test (a directory
  moved between two parents while observers look up names inside it,
  `docs/plan/notes/p6-rename-tests-design-2026-10-31.md` T2) when threads
  land and a mutation of the rename path can kill it."
- **(ii)**, for russ's table: "`RENAME_WHITEOUT`: dcfs replies EINVAL
  (`dcfs/dir_cache_fs.cc:1354`) where FUSE passes the flag through
  (`fs/fuse/dir.c:1319-1329`) and ext4, XFS and btrfs support it with
  CAP_MKNOD; xfstests `generic/078` is notrun because of it. Intended
  divergence (`docs/design.md` says so, T1 expects it) or a bug (a fix
  slice)? Open; the P6 rename note and T1 list it as an open divergence."

## Update 2026-11-08: slice W (F321)

RENAME_WHITEOUT is no longer outside the model or refused: the model has the
flag `whiteout` (`RenamedNames`: m takes what n held, n a new object that
phase 3 leaves unknown; cell `rename_whiteout_test`; known bug
`rename_whiteout_records_absent`), `DirCacheFS::Rename` passes it to the
backing, `rename_diff_test` has its cases, and `generic/078` is off the
notrun lists. The passages above that say WHITEOUT stays out of the model,
or dcfs replies EINVAL to it (sections 0, 2, 3.2, 3.4, 4, 5 and 6,
appendices A and C, and the Q2 ruling), record the state before W.

F321 asked for a known-bug cell for a non-atomic whiteout. The cell is
`rename_whiteout_records_absent` instead: the whiteout is one backing step,
so the bug worth catching is the cache's record (phase 3 writing the old
name absent as for a plain move), which violates `CacheNeverWrong`. The model
leaves out `RENAME_WHITEOUT | RENAME_NOREPLACE` and a whiteout across
directories. The code leaves the old name unknown after the rename, as the
model does (an earlier version filled it at once, which put an interruption
point after the syscall: review Opus r1 of 2026-11-16).

`generic/078` ran and passed with dcfs on ext4, xfs and btrfs (temporary
`xfstests_run=generic/078` targets, one per filesystem, not kept, so there is
no capture to quote); it was `notrun` on all three before, and its line is off
each notrun list.
