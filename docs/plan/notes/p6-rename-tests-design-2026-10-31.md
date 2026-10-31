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
   but only on the one filesystem it was written for.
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
- **R3** observer atomicity, as above, with concurrent lookups, readdirs
  and opens of both names (the brief's change 2: not relying on the
  kernel's `lock_rename`).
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

(to fill)

## 4. Test design: the tests that fail first

(to fill)

## 5. Environment and incident history

(to fill)

## 6. Slices, order and open questions

(to fill)

## Appendix A. Requirements table

Status: **covered** (a test asserts it against an oracle), **partial**
(some cases, or a hand-written oracle on one filesystem), **uncovered**.
"pjd" is the pjdfstest `rename/` shard, by file name only (section 0).

| Id | Source | Today's dcfs behavior | Status |
|---|---|---|---|
| R1 | man DESCRIPTION; POSIX DESCRIPTION | phases 1-3, `dir_cache_fs.cc:1413-1476` | partial: `rename.sh:328-488`, ext4, hand-written |
| R2 | man "does nothing"; POSIX "no other action" | `same_inode`, `:1407` | partial: pjd only **(unverified)** |
| R3 | man "never find it missing"; POSIX "remain visible" | relies on the kernel's `lock_rename` (`:1369-1377`) and phase 1 marking both names unknown | uncovered: no concurrent observer; the model's `EffectAtSyscall` covers it implicitly within D, under the lock |
| R4 | POSIX RETURN VALUE; man "leave an instance" | `End` and `ReresolveAfterFailure`, `:1444-1449`, `:1518` | partial: EEXIST only (`rename.sh:368`) and pjd |
| R5 | man ERRORS; POSIX ERRORS | rows below | partial |
| R6 | man RENAME_* | NOREPLACE and EXCHANGE passed through; WHITEOUT EINVAL (`:1354`) | partial: NOREPLACE covered, EXCHANGE files only (`rename.sh:382`), WHITEOUT divergent |
| R7 | design.md:183-196; CrashSafe | durable dirty row in phase 1, recovery re-stats | partial: `fault_power.sh:271-337` (phase 2), `fault_ace.sh:139-142`; no cut between syscall and phase 3 for EXCHANGE or across dirs |
| R8 | design.md:194-196; log.md:2637-2646 | no retry: 24.11 (`90811fa1`) removed it, phase 1 cannot refuse under the lock; the checker aborts if it would (`dir_cache_fs_test.cc:6122-6210`) | uncovered without the lock; the model replies EAGAIN there (`dcfs.tla:1097-1100`) |
| R9 | man (silent); POSIX (silent); Linux keeps the open file | `HoldForRemoval`, `:1432` | partial: unit only, `dir_cache_fs_test.cc:1925-1949`, `:5634` |
| R10 | man "directory ... children" (implied) | `LinkDentry` moves the subtree | covered: `rename.sh:400` |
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
| EDQUOT | quota on backing | backing | passthrough | uncovered |
| EEXIST | NOREPLACE; non-empty dir (some fs) | VFS `:4132`; backing | passthrough | covered (`rename.sh:368`), ext4 |
| EINVAL | ancestor; bad flags; WHITEOUT | VFS `:4119`, `:6288`; dcfs `:1354` | WHITEOUT refused | partial; WHITEOUT divergent |
| EISDIR | file over directory | VFS `:3742`, backing | served types | partial: pjd |
| ELOOP | path resolution | VFS | served symlinks | partial: pjd |
| EMLINK | parent at the link limit | backing only | passthrough | uncovered; impractical (ext4 `dir_nlink`); explain, no test |
| ENAMETOOLONG | component or path | VFS, dcfs, backing | design.md:150-166 | partial: pjd |
| ENOENT | missing old; EXCHANGE missing new | dcfs `:1383`, `:1403`; VFS | cached resolve | partial |
| ENOMEM | kernel memory | kernel | none | impractical; explain, no test |
| ENOSPC | backing full; the cache DB full | backing; dcfs's phase 1 write | passthrough; the DB case **(unverified: which errno)** | uncovered |
| ENOTDIR | directory over file; trailing slash | VFS `:3738`, `:6334-6348` | served types | partial: pjd |
| ENOTEMPTY | over a non-empty dir | backing; VFS `:4128` | passthrough | partial: pjd |
| EPERM | sticky; immutable | VFS `:3732`, backing | served modes | partial: pjd, `backing_test.cc:1525` |
| EROFS | read-only mount or backing | VFS (`mnt_want_write`, `:6319`), backing | passthrough | partial: pjd |
| EXDEV | across mounts; at a stub | VFS `:6306`; dcfs `:1359-1362` | stub EXDEV | covered at a stub (`rename.sh:448`) |
| ENOSYS / EOPNOTSUPP | no RENAME2; boundary | FUSE maps ENOSYS to EINVAL (`fuse/dir.c:1330-1333`); dcfs at a boundary | EOPNOTSUPP | covered at a boundary (`rename.sh:440`) |
| ESTALE, EINTR | dcfs's own | dcfs `:1365`, `:1423` | — | covered: unit tests |

## Appendix B. Test table

(to fill)
