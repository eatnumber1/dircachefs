---
id: rule-power-loss-recovery
kind: local
mechanized: none
audience: [author, protocol, correctness]
strength: rule
waits_for: [F613]
section: power-loss-recovery
order: 10
layout: block
title: A power loss or kernel crash
index: protocol
index_order: 130
index_with: daemon-crash-safe
---

dcfs must commit a dirty row durably before the backing syscall. Only a sync
point may remove the dirty row of a live object. After an unclean stop,
recovery must forget each cached attribute and each cached name of a dirty
inode. Before a start trusts a dirty row, the start must check for an unclean
stop, a new boot and a new instance of the backing filesystem.

<!-- background -->

This is harder. SQLite runs in WAL mode at `synchronous=NORMAL`, so an
ordinary commit is not fsynced, and the backing filesystem commits its
journal on its own schedule. Each comes back as some prefix of what was
written, independently. For the database that is the model's abstraction
(`formal/README.md`, "Abstractions"): a normal commit may be lost, a
`kSync` commit that returned may not, and the commits that survive are a
prefix. `sqlite_durability_test` checks it on ext4, xfs and btrfs (step
12.14, `test/qemu/guest/sqlite_durability.sh`) for one WAL generation
after a forced restart, its frames overwriting old ones in place, with no
checkpoint, restart or WAL growth during it: the cache disk under
dm-log-writes, every FLUSH prefix of the log after the start, write
subsets between FLUSHes that keep every FUA write, and torn multi-block
writes (the WAL's writeback among them) replayed and recovered by the
filesystem and by SQLite; each recovered database is the state after some
commit, never before the last acknowledged `kSync` commit. The regime
after a clean shutdown (an empty WAL that grows) and crashes inside a
checkpoint are not tested. Without further measures the database could come
back **behind** the backing filesystem (phase 1 lost, the syscall kept: a
deleted file still cached as present) or **ahead** of it (phase 3 kept, the
syscall lost: a created file cached as present, or an unlinked name cached
as absent while the file still exists, invisible forever).

The durable dirty set closes both:

- **Behind:** phase 1's dirty rows are fsynced before the syscall is
  issued. If the syscall survived, the dirty rows did too.
- **Ahead:** dirty rows are removed only by a sync point, each after the
  backing filesystem's own proof that what it stands for is durable ([Sync
  points](#sync-points), "What a sync is"). If the syscall was lost, its
  dirty rows are still there (the phase 1 commit was durable, and nothing
  removed them since).

At a start that may not trust the dirty set ([What the clean-shutdown flag
adds](#what-the-clean-shutdown-flag-adds): an unclean stop, another boot or
another instance of the backing),
`RecoverDirty` forgets everything cached about each dirty inode (but a row
carried from an orderly stop that the crashed run did not touch), in one
transaction: attributes unknown, xattr rows deleted and the set incomplete,
the symlink target dropped, every dentry in it (as a directory) forgotten and
the listing incomplete (a lost change may have added names), and every dentry
pointing at it unknown (its name may have changed); an atime-only row (step
23.8) has only its attributes made unknown. Inode rows are kept, so
NFS handles still resolve and are verified when next opened. The dirty set is
kept, and a WARNING reports the count and whether `boot_id` changed. Then,
once the source's mount fd is set (`Startup`, which main.cc and the tests
call: `StartRun`, `InitRoot`, then the probe), every inode
that was in the set for a mutation (not an atime-only row, nor the root) is
probed by handle
(`ProbeRecoveredRows`, step 12.4b): a crash between a removal's backing
syscall and its phase 3 leaves the removed object's row, which no name leads
to any more (recovery made them unknown) and whose recorded link count is not
0; if the object is gone (`ESTALE`) or has no link left, the row goes, a
directory's too. One that still exists keeps its row, its attributes unknown
for the next access to read. The probe is bounded by the dirty set and costs
one `open_by_handle_at` and `statx` per dirty inode: after a daemon crash
(same boot) the inodes are in the backing filesystem's cache, about 10-20
microseconds each; after a power loss each is an inode-table read, which on a
spinning disk can take seconds for thousands of dirty inodes. Start-up after a
crash is slower by that much (`BM_Recovery`'s numbers move with it). The
probed inodes stay in the dirty set, as every recovered one does: after a
daemon crash the crashed run's backing changes may be in the page cache only,
and a power loss before the next sync could still undo them, so only a
sync point takes them out (the first that a change of the new run drives: a
start alone sets no timer, and wakes no disk for them later). Recovery may
therefore crash and start again any number of times: a crash during the probe
leaves the inodes not yet probed to the next start, which recovers them again
(the second pass finds them already unknown) and probes them (step 12.6b; before
it the dirty set was emptied with recovery, and such a crash lost them:
`formal/known_bugs/lifetime_probe_list_in_memory`).

So a power loss costs re-reading the entries mutated since the last sync
point, and never serves state the backing filesystem did not keep.

**A crashed backing filesystem** (step 11.5: `FS_IOC_SHUTDOWN`, xfstests'
`godown`, or a disk that fails every I/O): dcfs keeps serving what it has
cached (the backing filesystem's durable state, or a mutation it reported
done, whose dirty row stays); every operation that reaches the backing
filesystem fails with its error (`EIO` after a shutdown): mutations,
including one already past phase 1 whose syscall fails (its names stay
unknown), a create whose syscall succeeded but whose probe of the new
object fails (it replies `EEXIST`, as in [Phase 3](#phase-3)), opens of
file contents, and
fills. Every sync point fails or proves nothing, so the dirty set survives: a
stopped xfs fails the `statx` after each `fsync`, btrfs its last `START_SYNC`,
and ext4 the `fsync` of the root or, if its journal aborted while idle, every
change that would prove the commit. A program's sync (`DCFS_IOC_SYNC`) is one
`syncfs`, which fails (xfs, and ext4 from Linux 6.13), or the fsync of the
source's root that follows a `syncfs` that succeeded does; the rest of this
paragraph is about that `syncfs`. The stop makes no sync and is
clean; the administrator's remount makes another instance of the
filesystem (a new unique mount id of SOURCE's mount), so the next start
recovers the dirty set (`formal/dcfs_steps.tla`, `StartTrusts`;
`known_bugs/start_trusts_new_instance`). Linux 6.12's ext4 answers
`syncfs` with success once shut down, writing nothing
(`fs/ext4/super.c:6303-6304` at v6.12; 6.13 made it fail), and fails
every fsync (`fs/ext4/fsync.c:135-136` at v6.12; `:134-136` at v7.3-rc7),
so on a kernel before 6.13 a program's sync fsyncs a writable source's root
after its `syncfs`. Nothing clears the shutdown flag while the superblock lives
(ext4 at v6.12 only sets it: `fs/ext4/ioctl.c:825-836`, `fs/ext4/super.c:704`),
so an fsync that succeeds after the `syncfs` means the filesystem was not
stopped while the `syncfs` ran. It does not cover the window inside
`sync_filesystem` after `ext4_sync_fs` checked the flag on 6.13 and later, where
no fsync follows; a stop there goes unseen by the program, and dcfs's rows stay
(`formal/limitations/writeback_syncfs_idle_abort`). From 6.13 on the fsync is
not made for an ext4 source (russ, 2026-10-24: "let's only do that on 6.12 and
not 6.13"): Linux 150c174a6053 (v6.13-rc1) made a stopped ext4's `syncfs` fail
itself, so there the fsync would only cost a backing call per sync point. It is
made for every other filesystem on every kernel, because a stopped f2fs answers
`syncfs` with 0 (`f2fs_sync_fs`, `fs/f2fs/super.c:2139-2140` at v7.3-rc7) and
fails every fsync (`f2fs_sync_file`, `fs/f2fs/file.c:474-475`, same version),
and it is not read-only, so the `fstatvfs` guard does not see it. A stopped xfs
fails `syncfs` itself since v5.17 (2d86293c7075 and 5679897eb104;
`xfs_fs_sync_fs`, `fs/xfs/xfs_super.c:874-876`, and `xfs_log_force`,
`fs/xfs/xfs_log.c:2831-2832`, at v7.3-rc7; the guest pins it,
`test/qemu/guest/kernel_facts_test.cc:ShutDownXfsFactsTest`; at v6.12 the same
lines are read from the source, not run, until the 6.12 tier, F613), so a sync
point skips the fsync of an xfs source (F752). An fsync of an idle xfs root
would not catch a stop anyway: `xfs_dir_fsync` returns 0 without looking at the
shutdown. Which kernel it is comes from its release (`uname`) and which
filesystem from the source's `f_type`, both read once at the start
(`BackingFilesystemFor`): no probe can stop the user's filesystem to ask. No
6.12.y release carries the change, to 6.12.114 (2026-10-21; the commit has no
`Cc: stable` tag): git.kernel.org refused the fetch, and the stable tree's
`linux-6.12.y`, read at its mirror `github.com/gregkh/linux` (to 6.12.113), has
no backport among its commits to ext4's super-block source, whose `ext4_sync_fs`
still returns 0, and 6.12.114's `ChangeLog-6.12.114` and patch from 6.12.113
(`cdn.kernel.org`) do not touch the file; on 6.12.114 `backing_test`'s stopped
ext4 keeps its dirty set only through the fsync. `kernel_facts_test` would fail
on a 6.12.y that carries it. A read-only source is not fsynced: it has nothing
to make durable, and some read-only filesystems have no fsync of a directory
(erofs, `fs/erofs/dir.c:125` at v7.3-rc7: `EINVAL`) (`SyncfsMadeDurable` in
`SyncBacking`, step 24.4: before it, `fault_shutdown_test_ext4` on 6.12 found
the dirty set cleared by a sync point, and after the remount a file served with
contents the backing filesystem had lost). A start over the crashed filesystem
without a remount fails on xfs (the open of SOURCE fails) and over a filesystem
that went read-only by itself (below); after an ext4 shutdown it succeeds,
serves nothing new (a create through it fails: the filesystem refuses it), and
what it re-reads of a dirty directory stays dirty (recovery keeps the rows until
a sync point succeeds, and every sync point fails). Once the backing filesystem
is mounted again, the next start recovers and everything served matches the
backing filesystem (`fault_shutdown_test`, ext4, xfs and btrfs, each flavour of
the ioctl; on the pre-12.6 code its "recrash" scenario, a daemon crash and a
re-read before a `nologflush` shutdown, served a name the backing filesystem had
lost).

A stop sent through dcfs ("Stopping the backing filesystem", under
"Ioctls"; row F1442) lands between two requests, since dcfs serves one at a
time: no mutation of dcfs's is between its phase 1 and its phase 3 then,
and a sync point either finished before it or runs after it and fails. What
the dirty set covers is what a crash at that instant may lose, and the
remount gives the next start the state the stop left
(`formal/dcfs_steps.tla`, `BackingStop`, `Remount`; `StopSafe`,
`NoClearWhileStopped`). Native ext4 and xfs differ after a stop: ext4
answers a stat of an inode it holds and xfs fails it with `EIO`
(`kernel_facts_shutdown_test.cc`, `AStatAfterAStopFailsOnlyOnXfs`); dcfs,
whose cache and the kernel's answer it, is ext4's there (russ,
2026-12-19: "As today"). The administrator unmounts dcfs, mounts the
backing filesystem again and starts dcfs; the daemon logs the stop at
WARNING.

**A filesystem that went read-only by itself** after an error (btrfs's
transaction abort; ext4's `errors=remount-ro`, which Linux 6.15 marks
`emergency_ro`) still shows changes its disk never got. btrfs answers
`syncfs` with success: `sync_filesystem` returns at once for a read-only
superblock, and the write error reaches only the first `syncfs` of each
open file (ext4 from 6.15 keeps failing it, as `fault_shutdown_test_ext4`
shows). So a sync point after the first one cleared the dirty set of
those changes; after the operator's remount took the changes back, the
next start had nothing to recover and served the lost objects as
present (step 11.5's review; `fault_shutdown_test_btrfs`'s "ro" showed a lost directory served). ext4
on 6.12 to 6.14 does not go read-only: it stops, with the shutdown flag
`FS_IOC_SHUTDOWN` sets and no mark that mountinfo or `statfs` shows
(`fs/ext4/super.c:703-704` at v6.12; 6.12 stopped setting `SB_RDONLY`
there), so to dcfs it is a shut-down ext4 (above: its sync points fail at
the fsync of the root, and a start
over it succeeds). Two guards (step 11.5): a sync point fails, keeping the
dirty set, when `fstatvfs` reports the source read-only
(`NotGoneReadOnly`, after each sync, a program's too). One that was so when the
run started, and that no sync point has found writable since, answers a
program's sync or its read-only remount of dcfs as natively, with success, and
no sync point clears a row of it (`CanMakeDurable`): an error may have made it
read-only on this boot before the start, after an earlier run's changes
(F3121);
and dcfs refuses to start over a source whose superblock is read-only (or
`emergency_ro`) under a read-write mount (`ForcedReadOnly`,
`dcfs/mounts_below.h`), since its memory may show recovery and the fills
what a remount takes back. A source
mounted read-only on purpose is read-only in both, and is accepted. One
case looks the same and is not an error: `mount -o remount,ro` of one
mount of a superblock makes the superblock read-only while its other
mounts (bind mounts, btrfs subvolumes) stay read-write. dcfs over such
another mount refuses to start, and a running one fails every sync point
(the dirty set stays, the run ends unclean): remount it read-write again,
or mount SOURCE read-only (step 11.5b).
