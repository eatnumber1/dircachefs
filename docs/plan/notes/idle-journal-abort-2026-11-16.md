# D3 (24.8): first reading of the idle ext4 journal abort

Gray, 2026-11-16. Reading, and one model configuration; no guest run backs
a claim below. It says what the kernel source gives, what the model
shows, and what a guest run has to settle.

## What the source gives (Linux v6.18, the pinned kernel)

All lines are at the mainline release v6.18 (the mainline Linux tree at tag
`v6.18`; the tree read holds the mainline tags and no stable `v6.18.N` or
`v6.12.N`). The pin floats by patch level
(`third_party/linux/README.md`, "Series, not version"), so a stable release's
lines may differ; which stable release the guest runs is not read here.

- `ext4_sync_fs` (`fs/ext4/super.c:6341`) returns early only on
  `ext4_emergency_state` (`fs/ext4/ext4.h:2299`: -EIO for the shutdown flag,
  -EROFS for the emergency read-only flag), then asks
  `jbd2_journal_start_commit` (`fs/ext4/super.c:6370`) and waits with
  `jbd2_log_wait_commit` only when that returns 1.
- `jbd2_journal_start_commit` (`fs/jbd2/journal.c:570`) returns 1 only when
  a transaction is running or committing; on an idle journal it returns 0.
- `jbd2_log_wait_commit` (`fs/jbd2/journal.c:652`) is the call that turns an
  aborted journal into -EIO (`fs/jbd2/journal.c:690`).
- ext4's own error path sets the emergency read-only flag after aborting
  the journal: `ext4_handle_error` (`fs/ext4/super.c:689`) calls
  `jbd2_journal_abort` and sets `EXT4_FLAGS_EMERGENCY_RO` (not for
  errors=continue, but a forced error, `force_ro`, sets it whatever
  `errors=` says, except errors=panic, which panics first (a kernel crash,
  the power-loss case): `continue_fs`, `fs/ext4/super.c:694`, and the panic
  branch before `set_bit` in v6.18). A journal that jbd2
  aborts by itself (`jbd2_journal_abort`, `fs/jbd2/journal.c:2549`, from a
  commit's I/O error) does not pass through it at that moment.
- It does at the next journal handle. `ext4_journal_check_start`
  (`fs/ext4/ext4_jbd2.c:65`) runs when a handle starts; for an aborted
  journal ("Detected aborted journal", `fs/ext4/ext4_jbd2.c:87`) it calls
  `ext4_abort`, which reaches `ext4_handle_error` with `force_ro`, and
  returns -EROFS. So the window lasts only until a handle starts, and
  that includes the handles of `sync_filesystem`'s own writeback
  (`fs/sync.c:30` at v6.18 runs `writeback_inodes_sb`, then `sync_fs(sb, 0)`,
  then `sync_inodes_sb`, then the waiting `sync_fs(sb, 1)`): the handles of
  the two writebacks come before the waiting `ext4_sync_fs(sb, 1)`.
- `syncfs(2)` is `sync_filesystem` (`fs/sync.c:30`, `SYSCALL_DEFINE1(syncfs)`
  at `fs/sync.c:149`), not `ext4_sync_fs` alone: it returns 0 at once for a
  read-only superblock (`sb_rdonly`, `fs/sync.c:43`), returns the error of
  `sync_blockdev` (`fs/sync.c:70`, which includes a block device's recorded
  write error) and `syncfs` then folds in the superblock's writeback error
  with `errseq_check_and_advance` on `s_wb_err`. Whether a commit's I/O
  error reaches either of those is for the guest run to settle (item 2).

So by reading, a journal that aborted by itself while idle, on a filesystem
not shut down and not in emergency read-only, gives a `syncfs` that succeeds
without the abort being looked at only if no handle starts between the abort
and the `syncfs`, and `sync_blockdev` and the writeback error stay clean. The
model's configuration is an over-approximation of that: it is a syncfs with no
handle since the abort. Mainline v6.12 reads the same in `ext4_sync_fs`
(`fs/ext4/super.c:6296`, call at `:6324`; `jbd2_journal_start_commit`,
`fs/jbd2/journal.c:576`, `jbd2_log_wait_commit` `:648`, -EIO `:686`; its
early return tests only the shutdown flag, and returns 0 for it). There
`ext4_handle_error` (`fs/ext4/super.c:692`, v6.12) sets `EXT4_FLAGS_SHUTDOWN`
for a forced error (not `SB_RDONLY`), and v6.12's `ext4_sync_fs` returns 0
with that flag set: commit 150c174a6053 ("ext4: return error on syncfs after
shutdown", v6.13-rc1) is what makes it return -EIO
(`SyncfsReportsStoppedExt4`, `dcfs/kernel_release.h`; docs/design.md, "A power
loss or kernel crash", whose paragraph on a crashed backing filesystem says
what a stopped ext4 does to `syncfs`). So on v6.12
a handle after the abort does not make `syncfs` fail; dcfs sees the abort in its
fsync of the source's root, not in `syncfs`. The v6.18 emergency read-only check
(`ext4_emergency_state`) came with commit 0a1b2f5ea987 ("ext4: add
ext4_emergency_state() helper function", first in v6.15-rc1). Neither closes the
window before a handle starts.
The trigger is a jbd2-internal abort with no handle after it; whether a
guest can arrange one is the first item below.

## The model (limitations/idle_journal_abort)

`formal/limitations/idle_journal_abort.tla` makes the syncfs succeed and persist
nothing (`SyncBarrier <- AbortedSyncfs`). TLC finds `CrashSafe` violated with a
counterexample nine states long (a host TLC run, 2026-11-16; the configuration
explores 137 states in all): create f, a sync point, then a power loss that
keeps the cleared dirty set and loses the create. It is a limitation, not a
known bug: by reading, the sync point has no signal to act on (whether
`sync_blockdev`, the writeback error or the root's fsync reports the abort is
item 2 below).

## What a guest run has to settle

1. How an idle ext4 journal is aborted from a guest with no shutdown flag and
   no handle started between the abort and the `syncfs` (any write, create or
   writeback that starts a handle makes `ext4_journal_check_start` set the
   emergency read-only flag whatever `errors=` says, except errors=panic,
   which panics: a kernel crash, the power-loss case). `FS_IOC_SHUTDOWN` sets
   the shutdown flag, which `SyncfsFailsOnStoppedSource`
   (`dcfs/kernel_release.h`) already covers, so it is not the case.
   Candidates to try: an I/O error on the journal's block (device-mapper
   error target under the ext4) while the commit thread is the only writer,
   and whatever 24.2's 6.12 failure `fault_shutdown_test_ext4` (it served data
   the backing lacked; row F39) used to expose it.
   Also whether `ext4_journal_bmap` (`fs/ext4/super.c:5830`, which aborts the
   journal when the bmap fails) is another way in.
2. What `syncfs` and an fsync of the source's root return after it, on the
   pinned 6.18 and on 6.12 (the 6.12 tier, F613, is the only place a 6.12 run
   exists).
3. What a later write does (it fails, or is lost silently) and whether the
   data of an earlier sync point survives a crash.

## What follows

If 2 shows the abort unseen, the limitation stands and the design says what a
sync point proves (a syncfs that succeeds does not prove durability on an
ext4 whose journal aborted idle); if a later backing call reports it (the
write that needs a transaction fails), the protocol may keep the dirty set
from then on, and that change gets its own model step and test first.
