# A deterministic sqlite_durability: the model first, then exact classes

Researched by: Sonnet 5.5 (2026-12-16)

Status: design note for russ to read; rewritten after his redirect of
2026-12-16. No code was changed. Counts come from recordings of today's
test (section 0) and from the reference WAL's operation table. Everything
about a kernel is from reading Linux v6.18 (the tag; the guests run
6.18.68, a stable release of it), and every kernel path is cited by symbol
at that version. A path that starts with `test/`, `dcfs/`, `formal/` or
`docs/` is this repository at main `51e2642e9`.

russ's rulings that this note answers:

- (2026-12-14) "The tests should be made deterministic, so the cache key is
  always accurate. If the test is timer reliant or relies on the
  interleaving of two timers, all possible interleavings of those timers
  should get added as separate tests with their own cache keys."
- (2026-12-14) "Sort writes, enumerate partitions": sort each epoch's
  ordinary writes by sector before tearing, and make the timer-made epoch
  partitions into targets.
- (2026-12-16) "The 100 count isn't a limit, it's a canary. Tests which have
  more than that many interleavings means we need a different approach. The
  point here is that we have formally sound and complete test coverage, so
  if we can't cover every interleaving, subsampling them may be necessary but
  is a compromise we need to approach carefully and thoughtfully." And his
  "Yes I agree" to this approach: the persistence contract of each
  filesystem is a TLA+ model that dcfs's recovery is checked against, so
  completeness comes from the model; the guest tests check that the code
  matches the model on the states they reach, one target per distinct dirty
  state at a possible timer firing, an exact equivalence class and not a
  sample.

## Summary

1. **The model already covers the backing filesystems and not the cache
   filesystem.** `formal/` has every crash state of the backing filesystem
   under five regimes, the barriers each sync step makes (with Linux v6.18
   citations), and timer-free persistence (anything may persist at any
   moment). The cache database is an axiom there (`dbOpts`: a crash leaves
   the last synced commit or a later one), checked only by
   `sqlite_durability_test`, and that by sampled disk states. The gap is a
   model of what a cache filesystem leaves of a WAL file, and of SQLite's
   WAL recovery on it, from which `dbOpts` is a theorem (section 4). The
   model has no timer, so a timer needs no enumeration there: every
   persistence event is a nondeterministic step, and completeness is the
   model checker's.
2. **A dirty state is the content-free image of what a filesystem has not
   persisted** (section 5), and the guest test's job is to check that the
   real filesystem, fired at a point with that dirty state, persists no
   more and no less than the model allows. Two firings with the same dirty
   state emit the same writes up to where on the disk they land, for the
   reasons and with the failure modes in section 6.
3. **Counts** (sections 5 and 7). At the 23 op boundaries of the full
   script the cache filesystem has at most 21 distinct dirty states
   (13 distinct counts of unsynced commits). Inside the commits there are
   331 positions; the model distinguishes 43 states there and the
   filesystems' data writeback distinguishes up to about 140 lengths of
   dirty run. **That last number is over 100.** It is where a different
   approach is needed, and section 7 proposes it: the dirty run's length does
   not change what a commit emits, so it belongs to the model (all subsets,
   checked exhaustively by TLC), not to targets.
4. **Two firings** reduce to the pair of classes of their dirty states when
   the components of the state are independent: a commit persists metadata
   and ordered data, never an overwritten WAL page, so firing 1 does not
   change what firing 2 finds in the data component (section 7). That
   independence is a kernel fact per filesystem, pinned by a kernel-facts
   test; where it fails the count goes back over 100 and the answer is the
   model again.
5. **Slices** (section 9, superseded by section 15): the model module
   first, then the class generator, then the targets; the QEMU targets and
   1,100 lines of shell are deleted. Since 2026-12-17 a target is a cut, not
   a recording and a replay: sections 12 to 15 replace sections 3, 8 and 9
   and the pipeline of section 1.

## 0. What was measured

Today's targets, run remotely (TCG, `--config=remote`; the result of the first
batch was served from the cache, the second was a rerun on purpose with
`--nocache_test_results`, the third is run 1's workload with a scratch line
that prints the log's entries, reverted). The epoch lines are the test's own
`SQLITE-DURABILITY epoch` output; "orders" is the product over epochs of
n! for n ordinary writes, "subsets" the product of 2^n. Scratch: the two
logs are under
`sqlite-det/` in the session scratchpad
(`run1.out`, `run2.out`, summarised by `tab.py`).

| run | fs | log entries | FLUSH epochs | ordinary | largest epoch | subsets | orders | script s |
|---|---|---|---|---|---|---|---|---|
| 1 | ext4 | 250 | 29 | 66 | 8 | 7.4e19 | 2.0e24 | 26.5 |
| 1 | xfs | 151 | 23 | 41 | 8 | 2.2e12 | 2.3e11 | 17.7 |
| 1 | btrfs | 262 | 15 | 108 | 19 | 3.2e32 | 3.0e67 | 13.2 |
| 1 | ext4 short | 166 | 16 | 30 | 8 | 1.1e9 | 3.2e13 | 4.6 |
| 2 | ext4 | 251 | 30 | 66 | 10 | 7.4e19 | 5.1e26 | 26.5 |
| 2 | xfs | 151 | 23 | 41 | 8 | 2.2e12 | 2.3e11 | 20.2 |
| 2 | btrfs | 260 | 15 | 106 | 17 | 8.1e31 | 8.9e64 | 11.9 |

The second recording differs from the first on ext4 (30 epochs, largest
epoch 10, not 8: the same 66 writes in other epochs) and on btrfs (260
entries, 106 writes, largest epoch 17, not 19), and agrees on xfs. Same
inputs, different logs: the nondeterminism, measured.

russ's "about 3e35" is the subsets count (2^n) of a btrfs recording with 118
ordinary writes; the recording here has 108. Orders (every order of the
writes within each epoch) is the larger number, 3e67 for btrfs. Either way it
is far over 100, and it is the number the sort removes as an input.

What the recordings show about timers: the TCG script ran 13 to 27 seconds
of real guest time. ext4 (five-second commit) has about a dozen FLUSHes
more than the script's explicit ones (29 against about 17 plus the
unmount's); btrfs (30 s) and xfs (30 s) have only the explicit ones. So
timer-made epochs happened on ext4 in every recording and on xfs and btrfs
only when a run was slow enough, which is the nondeterminism russ ruled on.

## 1. Every source of nondeterminism in today's test

"Recording" is the dm-log-writes log; "states" are the crash states
`epoch_states` generates from it. A source matters when it changes the
verdict or the set of states judged.

### 1.1 In the recording

| # | source | where | what it moves |
|---|---|---|---|
| R1 | Order of an epoch's ordinary writes | `drivers/md/dm-log-writes.c:normal_end_io`: an ordinary write is queued on `unflushed_blocks` at its completion, in completion order; a FLUSH splices the list at issue (`log_writes_map`); a FUA write is logged at completion (`normal_end_io`) | the log order of ordinary writes is the order the lower disk completed them, so with QEMU it is the host's aio order. The test indexes writes by position (x), so subset masks, which writes are torn and which are sampled depend on it |
| R2 | Which epoch a write falls in | same file: a write that completes before a FLUSH is issued is in that FLUSH's epoch, one that completes after it is issued is in the next | a race between a write's completion and the FLUSH's issue; the epoch boundaries move by one write |
| R3 | Block-layer reordering | `block/elevator.c:elevator_set_default`: a one-queue device gets mq-deadline, which dispatches writes in sector-sorted batches (`block/mq-deadline.c:write_expire`: `write_expire` is five seconds, a soft limit) plus plugging and merging; the dm target sits above this queue, so the log shows the completion order after it | the dispatch order is a function of what is queued when the queue runs, so of timing |
| R4 | virtio-blk backend completion order | QEMU's block layer completes writes from aio in any order | R1 again; the main host-side source |
| R5 | Writeback: the flusher's 5 s tick and 30 s expiry | `mm/page-writeback.c:dirty_writeback_interval` (500 cs), `dirty_expire_interval` (3000 cs); `fs/fs-writeback.c:wb_workfn` | a data flush the script did not ask for, when a dirty inode is 30 s old; the script models it with ops `wal-writeback`, `cache-writeback`, `cache-writeback-2` (`sqlite_durability.sh:script_full`) |
| R6 | ext4 journal commit timer | `fs/jbd2/journal.c:commit_timeout`, `kjournald2`, `j_commit_interval` (`HZ * 5`), `fs/jbd2/transaction.c:jbd2_get_transaction` (armed when a transaction starts), `include/linux/jbd2.h:JBD2_DEFAULT_MAX_COMMIT_AGE`; the commit record is `REQ_PREFLUSH \| REQ_FUA` (`fs/jbd2/commit.c:journal_submit_commit_record`) | one FLUSH and one FUA write, and the journal and ordered data before it, five seconds after the transaction began, wherever the script is then. The main timer source on ext4 |
| R7 | xfs log worker and AIL | `fs/xfs/xfs_log.c:xfs_log_work_queue`, `xfs_log_worker` (`xfs_log_force`, `xfs_ail_push_all`; `fs.xfs.xfssyncd_centisecs`, 30 s, `fs/xfs/xfs_linux.h:xfs_syncd_centisecs`); `fs/xfs/xfs_trans_ail.c:xfsaild` (, 20 and 50 ms sleeps, a pass at a time); delayed buffer writes are sorted by block (`fs/xfs/xfs_buf.c:xfs_buf_delwri_submit_nowait`, `list_sort(..., xfs_buf_cmp)`) | a log force (FLUSH+FUA) and a push of the metadata, 30 s after mount and every 30 s; the "AGF and AGI" writes of the recording that failed (`sqlite_durability.sh:script_full`). The log force is also driven by every fsync, so xfs has the most FLUSHes |
| R8 | btrfs transaction kthread and cleaner | `fs/btrfs/disk-io.c:transaction_kthread` (: commits a transaction older than `commit_interval`, 30 s, `fs/btrfs/fs.h:BTRFS_DEFAULT_COMMIT_INTERVAL`), `cleaner_kthread` (woken by it), the commit writes the superblocks with FUA and flushes the devices (`write_dev_supers`, `barrier_all_devices`) | a whole transaction commit (a burst of ordinary writes, then FLUSH, then FUA superblock) 30 s after the transaction began |
| R9 | btrfs's own write order | `fs/btrfs/bio.c:should_async_write`, `btrfs_wq_submit_bio`: data bios needing a checksum go through a workqueue, so they reach the disk in the workers' order | R1 on btrfs, which is why btrfs has the largest epochs (19 ordinary writes) and the biggest numbers in section 0 |
| R10 | ext4lazyinit | `fs/ext4/super.c:ext4_lazyinit_thread`, `fs/ext4/ialloc.c:ext4_init_inode_table` | zeroing of inode tables after the mount, on a timer. Not a writer for these images: mke2fs on a regular file discards it and marks the tables zeroed (`test/qemu/guest/ramdisk_lib.sh:ram_disk_mkfs` says the opposite is true of a block device). Pin it with `-o noinit_itable` anyway, and check the log for it |
| R11 | Other kernel threads | `xfs_reclaim_worker` (`fs/xfs/xfs_icache.c:xfs_reclaim_worker`, 5 s), `xfs_blockgc_queue` (300 s), `xfs_inodegc_worker` (`xfs_inodegc_worker`); `kjournald2`'s checkpoint; discard and `s_sb_upd_work` | they do not write for this workload; `docs/plan/notes/sync-point-counts-2026-11-07.md` section 2 lists each with its trigger. Not part of the partitions, but each must be shown quiet by the log |
| R12 | The guest scheduler | 1 vCPU on ext4, 3 on xfs and btrfs (`test/qemu/BUILD.bazel`, `sqlite_durability_test_*`) | the order of dcfs's thread, the shell, strace and the kernel's workers; with three vCPUs the flusher and the test run at once |

### 1.2 In the test's own process

| # | source | where | what it moves |
|---|---|---|---|
| T1 | The seed is offset by the log index | `sqlite_durability_lib.sh:epoch_states`, `srand(seed + from)`, `from` the index of the epoch's FLUSH | a different number of entries before an epoch (one more timer-made FLUSH, a MARK, a discard) draws different random subsets of the same epoch |
| T2 | Each epoch's share of the budget depends on the epochs before it | `sqlite_durability.sh:REMAINING` (`cap=$((REMAINING / (EPOCHS - e)))`) | one extra epoch earlier changes the cap, so which epochs are exhaustive (`total <= cap`, `lib.sh:epoch_states`) or sampled |
| T3 | The tears and the sampling walk the writes in log order | `lib.sh:epoch_states`, `for (k = 0; k < b && tears < tear_cap; k++)`, and the `rand()` loop | with a cap, which writes are torn and which single writes are lost or kept is a function of R1 |
| T4 | Which operations' marks fall before an epoch's FLUSH | `sqlite_durability.sh:bounds` | the lower bound of the epoch; a mark is logged when the message is handled (a `dmsetup message`, `dm-log-writes.c`), against FLUSH entries that complete later or earlier by R2 |
| T5 | The workers' share of the states | `sqlite_durability.sh:WORKERS` (`$(nproc)`), `judge_share` | which worker judges which state; not the verdict (totals are summed), but the failure listing order |
| T6 | Real-time clocks in the guest | `sync_point` moves the wall clock with `date -s`; `T0`/`T1` read `/proc/uptime` | the sync point must stay driven by the wall clock; the durations are printed only |
| T7 | SQLite's salts, the filesystems' `i_generation` | `fs/ext4/ialloc.c:__ext4_new_inode` (`get_random_u32`), SQLite's WAL salt (`salt 3c67eb23-c342d143` in the recording) | the bytes written, never which writes. The fingerprints compare states of the same run (`REF_FPS`), so the verdict does not read them |
| T8 | Host mkfs | `test/qemu/uml_runner.cc:MakeImage`, with a random UUID and the host's time in every image | the image's bytes; ext4's hash seed matters only to an indexed directory, which the cache disk (two files) does not have |

The shape of the whole: R1 to R4 and R9 decide the order and the contents of
an epoch; R2 and R5 to R8 decide where an epoch ends; T1 to T3 turn either
into a different set of judged states; T4 decides the bound each state is
judged against. The verdict of a run is the same function of the states
(`oracle`), so a green run on one set of states says nothing about another.

## 2. What UML time travel removes

The guest under `time-travel=ext` has a virtual clock that moves only when the
controller grants it, and a disk (vhost-user virtio-blk, row F1540) whose
every request completes at its kick time plus a constant per kind
(`test/qemu/uml_verdict.h:kUmlExtDiskLatencies`: read 1,048,576 ns, write
2,097,152 ns,
flush 4,194,304 ns; completions at one time run in the order queued,
`time_travel_controller.h:calendar_`). One CPU.

| source | with time travel |
|---|---|
| R1, R4 | gone as noise. Writes complete at kick time + 2.1 ms, in avail-ring order; the log order is a function of the guest's history. Not gone as a modelling problem: the order is now always the submission order, so no run ever explores another (that is what the subsets are for) |
| R2 | a function of the latencies: a write kicked within 2.1 ms before a FLUSH's issue is in its epoch, one kicked later is in the next |
| R3 | the same code runs (mq-deadline is the default for a one-queue device), on the guest's history |
| R5, R6, R7, R8 | the timers run on the guest's clock, so they fire at a fixed guest time or not at all. They are not removed: a timer that fires, fires deterministically. Whether one fires is the question in section 10 |
| R9 | btrfs's workqueue order is a function of the one CPU's scheduling, which time travel makes a function of the history |
| R10, R11 | unchanged; quiet or pinned |
| R12 | the guest has one CPU (`NR_CPUS` is 1 in 6.18's UML, `test/qemu/uml_provides.txt`), so the judge's workers are one |
| T1, T2, T3 | not touched by time travel; fixed in section 3 |
| T4 | the same function of the history |
| T6 | `date -s` stays: it moves the wall clock, not the monotonic clock the filesystem timers read. To be shown by a kernel-facts probe that a guest in `ext` mode honours `settimeofday` (not verified) |

What it does not remove:

- **The guest's RNG.** `arch/um/kernel/um_arch.c` seeds the kernel from the
  host (`docs/plan/notes/uml-time-travel-ext-2026-12-14.md`, section 3a, open
  question 7). `get_random_u32` gives ext4 and xfs their `i_generation` and
  SQLite its salts (T7). These change bytes, not which writes happen, so the
  verdict does not move; but a guest log that is to be byte-compared across
  two boots (`uml_boots = 2`, below) must not print any of them.
- **The host's mkfs** (T8): the images differ per run. Pin them (fixed `-U`,
  fake time) only if the boot comparison needs the image bytes, which it does
  not.
- **The console.** `con0=fd:0,fd:1` raises a plain real-time irq when the host
  pipe is full (same note, open question 8). This test prints about 300 lines;
  the existing `time_travel_determinism_test` prints fewer. The two-boot
  comparison is the test of it.
- **SMP.** Races between CPUs are not explored, today or after. The test does
  not need them: the crash states are the model's, not a race's.
- **Preemption points.** Userspace runs in zero virtual time and the tick
  fires on the clock's movement, so a controller cannot cut a process between
  two syscalls. The classes below are at events the guest has.

A dependency that has gone: time travel served one disk, and now serves up
to three (`vda`, `vdb`, `vdc`, no gap; `raw` is an fstype nothing mounts;
`test/qemu/uml_verdict.h:kUmlExtMaxDisks`, main 94edb21d9). Today's test has
two disks (`vdb` the backing, `vdc` the cache): both can be virtual-time
disks, named `vda` and `vdb` in the new target. The log, replay and
copy-on-write devices are already loops over a tmpfs and stay so.

## 3. "Sort writes" (superseded by section 12: there is no replay)

**Where.** In the generation of the states, not in the recording and not in
the replay. The pipeline today:

1. `dmsetup create ... log-writes` and the run (`sqlite_durability.sh:LOGW`);
2. `crash_states log-list` writes `$ENTRIES`, one line per log entry in log
   order (`crash_states.c:cmd_log_list`);
3. `epoch_states ENTRIES FLUSH NEXT CAP SEED EXHAUSTIVE SPB`
   (`sqlite_durability_lib.sh:epoch_states`, called from
   `sqlite_durability.sh:REMAINING`'s loop)
   reads the epoch's entries and collects `fua[]` and `ord[]`
   (`lib.sh:epoch_states`), then prints states as strings of entry indices;
4. each state's indices go to `crash_states log-apply`
   (`sqlite_durability.sh:check_state`), which sorts them by index again
   (`crash_states.c:apply_items`, `qsort(items, ...cmp_item)`) so a later write
   to a
   sector wins, as on the disk.

The sort goes in step 3, right after the collection: order `ord[]` by
`(sector, sectors, log index)` before `p[]`, the tears, the
exhaustive masks and the sampling number
them. The state strings keep the entry indices, so step 4 is unchanged and
overlapping writes keep their completion order. That is the one thing the sort
must not break: two ordinary writes of one sector in one epoch were issued one
after the other (the filesystem waited for the first), so the second wins in
every state that has both; a state that has only the second, or only the
first, is legal and is still taken.

Three more changes belong with it, because without them the sort does not
make the states a function of the *set* of writes:

- **The seed** (T1): `srand(seed + from)` becomes a seed from the sorted
  list, for example a hash of the `(sector, sectors)` pairs of the epoch plus
  `dcfs_sd_seed`. Then the random subsets of an epoch depend on what the epoch
  wrote and nothing else.
- **The budget** (T2): the cap is a fixed number per epoch (or per target),
  not `REMAINING / (EPOCHS - e)`, so that an epoch's states do not depend on
  the epochs before it.
- **The FUA prefixes** are left in log order: a FUA write is logged when it
  completes (`drivers/md/dm-log-writes.c:normal_end_io`), so for those the log
  order is the
  completion order and a prefix is meaningful. They are not sorted.

What it leaves out:

- The order of the epochs and the position of each FLUSH (the firing classes,
sections 5 and 7).
- Which writes the filesystem made: a timer-made write is still a write of the
  epoch.
- How a filesystem split its bios. Two contiguous pages may be one entry or
  two; tearing is per entry (`lib.sh:epoch_states`: "a disk promises neither
  order nor
  atomicity within one request"). Coalescing adjacent same-epoch entries before
  tearing would make the states independent of the splitting, but it removes
  tears the disk could make; it is not part of the ruling and is not proposed.
- The FUA-versus-ordinary order inside an epoch, which the log does not hold
  (`sqlite_durability.sh:between-two-FLUSHes`).

What it buys, honestly: with time travel the order of an epoch's writes is
the same on every run of the same inputs, so the sort is not needed for
repeatability. It is needed for the other half of a cache key: a change of
the kernel, of dcfs or of the script (an input, so a new key) that moves
writes within an epoch, such as a btrfs worker finishing in another order,
should not change which states are judged by accident. And it is what makes
the host unit test of the generator meaningful: the same writes in any order
give the same states, which is a property `sqlite_durability_lib_test` cannot
state today (its synthetic logs have one order).

## 4. The model: how far formal/ goes, and the gap

### 4.1 What is there

- **The backing filesystem's crash states.** `formal/dcfs_base.tla:bSeq`
  is the sequence of backing states since the last durable point;
  `BCrash` and `MetaCrash` are the states a power loss may leave, under the
  regime `Reorder`: `"seq"`, `"metaprefix"`, `"ext4"` (an over-approximation
  of Ferrite's Definition 7, with each name's changes kept up to some point),
  `"xfs"` and `"btrfs"` (step 25.28f). `formal/README.md` ("The backing
  filesystem's crash consistency") says which states each leaves and why the
  protocol does not depend on the regime.
- **The barriers.** `Syncfs`, `FsyncOnly` and `ForceKinds`
  (`formal/dcfs_base.tla`) and `StepsPersist` (`formal/dcfs_sync.tla`): what
  each sync step persists, per regime, with Linux v6.18 symbols. It is the
  function "what a persistence event does given what is dirty" for the
  backing filesystem, written down and checked.
- **No timers, by over-approximation.** Persistence may happen at any moment
  in any regime; the model has no clock for the backing filesystem. The
  kernel's writeback is an optional step (`dcfs_sync.tla:KernelWriteback`,
  behind `WritebackClock`), there only because one design choice
  (`WrittenFileSync = "aged"`) reads it. So for the backing filesystem a
  timer firing is a persistence step the model already contains.
- **Properties.** `CrashSafe`, `CrashRefines`, `RenameCrashAtomic` and the
  rest, model-checked under the regimes (`formal/MC_crash_ext4.cfg`,
  `formal/MC_crash_metaprefix.cfg` and the others).
- **The cache database.** `formal/dcfs_base.tla:dbOpts` and `Commit` say a
  crash leaves the last synced commit or a later one (a prefix of the
  commits); `formal/durability.tla` adds how old a commit stays losable, with
  the durable points (an FSYNC, the periodic sync point) as steps.

### 4.2 The gap

1. **The cache filesystem is not modelled.** `dbOpts` is an axiom. What
   makes it true is a chain the model does not contain: dcfs's SQLite writes
   frames into the WAL file; the cache filesystem (ext4, xfs or btrfs) leaves
   some subset of the dirty pages and some size and times; SQLite's recovery
   keeps the longest prefix of valid frames that ends at a commit frame. The
   only evidence is `sqlite_durability_test`, which replays disk states with
   write subsets, sampled in the epochs it cannot enumerate (ext4 1 or 2
   epochs, xfs 2 and btrfs 3 of the recordings in section 0: 255 to 524,287
   subsets each). That is the compromise russ's message names, and today it
   is the only check of the axiom.
2. **What a filesystem's persistence events do with a WAL file is not a
   function in the model.** For the backing filesystem it is
   `StepsPersist`. For the cache filesystem the facts are the ones section 6
   cites (an overwrite of an allocated page is not in an ext4 commit's
   ordered list; an xfs log force writes no data; a btrfs commit writes no
   delayed-allocation data without `flushoncommit`), each stated nowhere
   except in the script's comment on `cache_flush`.
3. **No guest test pins those facts against the kernel**, so a kernel
   change that moved one would show up, if at all, as a sampled state that
   happened to be judged.

### 4.3 The module to add

`formal/cachefs_wal.tla` (name open), small, in the style of `durability.tla`:

- State: the WAL as a sequence of commits, each a number of frames
  (`Frames[c]`), with each frame's page dirty or persisted; the file's size
  and inode metadata dirty or persisted; per regime, the running metadata
  transaction and the committed-but-not-home set (ext4's checkpoint list,
  xfs's AIL).
- Steps: `AppendCommit(frames, kind)` (a normal or a synced commit; the
  frames dirty their pages in place, as the test's warm-up arranges: no
  growth), `Fsync` (persist the file's dirty pages and metadata), `FsCommit`
  (any moment: the regime's persistence of the running transaction, which
  persists no overwritten page), `Writeback` (any dirty page may persist, in
  ext4 and xfs; in btrfs only at a transaction or a log-tree commit, because
  a COW write is part of the file only then), `Crash`.
- Recovery: `Recover(file)` is the longest prefix of persisted frames whose
  last frame is a commit frame (the checksum chain abstracted to "persisted
  and every frame before it valid").
- Property: for every crash state, `Recover` is a commit index at or after
  the last synced one and at most the last written, that is, in `dbOpts`
  (and a synced commit survives once its fsync returned). TLC enumerates
  every subset of dirty pages for a small WAL (12 frames is 4,096 subsets
  per state), which is exactly the enumeration the guest test samples.
- Parametrised by regime; a known-bug configuration (an ext4 that wrote
  overwritten pages in the commit) must fail the property, as the
  `formal/known_bugs/` entries do.

This module also gives the guest test its oracle for "no more and no less":
`Persisted(regime, D)`, the set of pages and metadata a persistence event
makes durable given the dirty state `D` (section 5).

## 5. A dirty state, and how a recording yields it

### 5.1 Definition

Let `F` be the cache filesystem and `p` a point of the guest's run (an op
boundary of the script, or a point between two syscalls of one operation). The
**dirty state** `D(p)` is the image of what `F` has not made durable at `p`,
with the bytes and the disk addresses forgotten:

- (a) **dirty pages**: for each inode, the set of page indices dirty in the
  page cache, each marked as an overwrite of an allocated block or as a
  delayed allocation (no block yet);
- (b) **the open metadata transaction**: the set of metadata items changed
  since the last commit (an inode's size, `i_disksize`, times, extents, a
  bitmap, a directory entry); ext4's running jbd2 transaction, xfs's CIL,
  btrfs's running transaction;
- (c) **committed and not yet home**: ext4's checkpoint list, xfs's AIL (the
  items a log force made durable in the log and `xfs_ail_push_all` has not
  written to their places); btrfs has none, being copy-on-write;
- (d) **writes the disk has acknowledged and not flushed**: the ordinary
  writes since the last FLUSH, which the log (`dm-log-writes`) holds back to
  the next FLUSH;
- (e) **for a writeback timer**: which dirty inodes are older than
  `dirty_expire_interval` (30 s).

Two dirty states are equal when their (a) to (e) are equal as sets of
`(object, kind)`. Location (which sector an item lands on) is not in it.

### 5.2 How a recording yields it

(d) is in the log: the ordinary writes between a FLUSH and the next one
(`crash_states log-list`), with the caveat that the log orders them after the
marks, so the log does not say which of an epoch's writes were complete at a
given boundary. (a), (b), (c) and (e) are in the kernel's memory and are in no
log. Three ways to get them, in order of how far they can be trusted:

1. **From the workload** (exact for the WAL, the part the model is about):
   the operation table the test already records (`record`:
   commits before and after each operation) and the durable points (the WAL
   fsyncs, `synced_commits`) give, at every boundary, `d`, the last durable
   commit, and `e`, the last written: the dirty frames of the WAL are
   `(d, e]`. This is component (a) for the WAL file.
2. **By firing** (exact for what a commit does): run to `p`, make the
   filesystem persist (the timer, by a guest sleep of the filesystem's
   interval; or an explicit freeze), and read the writes that appear in the
   log until the next FLUSH. Their **shape** is `D(p)`'s observable image:
   the sorted list of `(sectors, flags)` plus the number of FLUSH and FUA
   entries, with the sectors reduced to the region they fall in (journal,
   WAL file, other metadata). Equal shapes are equal dirty states as far as a
   firing is concerned. This is the class key of the generator (section 8).
3. **By the kernel's own counters** (a check, not a key): `/proc/meminfo`
   `Dirty`, jbd2's `/proc/fs/jbd2/*/info` for the running transaction, the
   `jbd2:jbd2_start_commit` tracepoint. A kernel-facts test that the key of
   method 2 changes when and only when those do.

### 5.3 What was measured

Recording 3 is run 1's workload with the log's entries printed, to see which
epochs the op marks fall in (`ent.py` in the scratchpad). Component (a) for
the WAL, from the reference tables of the ext4 recording (the three
filesystems made the same 145 commits and 476 frames):

| quantity | value |
|---|---|
| op boundaries (before op 1 and after each of the 22 ops) | 23 |
| distinct `(d, e)` at the boundaries | 21 |
| distinct counts of unsynced commits `e - d` at the boundaries | 13: 0, 1, 3, 6, 7, 10, 13, 14, 27, 29, 31, 41, 43 |
| boundaries with no change since the one before (`wal-writeback`/`cache-writeback`; `unlink-d5-t1`/`cache-flush`) | 2 |
| positions inside commits (frames minus commits, 476 - 145) | 331 |
| distinct counts of complete unsynced commits with a commit in flight | 43 (0 to 42) |
| distinct counts of dirty WAL pages inside commits (an upper bound: the longest dirty run, 43 commits of about 3.3 frames) | about 140 |

Recording 3 is run 1's workload with the log's entries printed (a scratch
edit, reverted), to see which epoch each op mark falls in. Per filesystem:

| | ext4 | xfs | btrfs |
|---|---|---|---|
| epochs inside the script | 22 | 17 | 13 |
| distinct epochs the 22 op marks fall in | 15 | 15 | 15 |
| distinct length-shapes among the script's epochs | 16 | 13 | 12 |
| write entries inside the script (ordinary and FUA) | 89 | 47 | 111 |

Two things follow. The block log tells apart at most 15 of the 22 marked
boundaries on each filesystem: the others share an epoch with a neighbour, so
the log alone is not the dirty state (the ops table and the firing probe are).
And the shapes differ chiefly in one write: the dirty WAL run a persistence
event wrote, 336, 136, 832, 64, 176 and so on sectors (42, 17, 104, 8 and 22
pages), the same sequence on all three filesystems (the same commits), beside
fixed-size metadata writes (ext4's 8-sector journal blocks, btrfs's 32-sector
tree blocks, xfs's 8-sector log buffers). So the filesystem-level key is the
dirty WAL run's length plus a small metadata part, as section 6 argues.

## 6. Why two firings with the same dirty state give the same image

The claim is about the writes a persistence event emits: same `D`, same
shape (sectors in length, flags, FLUSH and FUA structure), the sectors
differing only by where the journal head, the allocator and the file's extents
put them. The argument is per filesystem from what each commit writes.

**ext4.** `jbd2_journal_commit_transaction` (`fs/jbd2/commit.c`) writes, in
this order: the data of the inodes on the transaction's list
(`journal_submit_data_buffers`, over `t_inode_list`), the transaction's
metadata buffers into the journal (descriptor blocks, then the buffers, at
`jbd2_journal_next_log_block`'s positions in `fs/jbd2/journal.c`), and the
commit block (`journal_submit_commit_record`, `REQ_PREFLUSH | REQ_FUA`). The
three inputs are the ordered-inode list, the transaction's buffers and the
journal head, and so: the list is (a)'s allocating writes (an inode joins it
through `ext4_jbd2_inode_add_write`, from `ext4_da_do_write_end` only when
`i_disksize` changes or the write extends the file; an overwrite of an
allocated page returns early and joins nothing), the buffers are (b), and the
head is persistent state, not dirty state. So a commit emits a function of (a)'s
allocating part and (b): an overwritten WAL page is not emitted by it, and the
`cache_flush` operation's comment in `sqlite_durability.sh` ("a FLUSH ... that
writes none of the WAL") records that the test already relies on it.

**xfs.** `xfs_log_worker` (`fs/xfs/xfs_log.c`) calls `xfs_log_force`, which
pushes the CIL (`xlog_cil_push_now`, `fs/xfs/xfs_log_cil.c`) to the log:
the CIL is (b), written at the log head; then `xfs_ail_push_all`, which
writes every item in the AIL to its place in sorted order
(`xfs_buf_delwri_submit_nowait`, `fs/xfs/xfs_buf.c`, `list_sort` by block):
the AIL is (c). No data page is written by either (`xfs_vm_writepages`,
`fs/xfs/xfs_aops.c`, is writeback's). So D must contain (c), the AIL, and
two boundaries with the same (a) and (b) but different AILs are different
classes: the AIL is the history of the previous commits not yet pushed home,
and a firing at 30 s intervals empties it.

**btrfs.** `btrfs_commit_transaction` (`fs/btrfs/transaction.c`) writes the
transaction's dirty tree blocks to newly allocated places
(`btrfs_write_and_wait_transaction`) and the superblocks with FUA
(`write_all_supers`, `fs/btrfs/disk-io.c`); it flushes delayed-allocation
data only with `flushoncommit` (`btrfs_start_delalloc_flush`, which tests
`FLUSHONCOMMIT`) and waits only for ordered extents already submitted. (b) is
the transaction, there is no (c), and (a)'s pages are not written. The
copy-on-write placement depends on the allocator's free-space state, which is
persistent state outside D.

**Where it could fail**, each a reason to probe and not to assume:

1. *A timer that starts writeback of data.* `wb_workfn`
   (`fs/fs-writeback.c`) writes dirty pages of inodes older than
   `dirty_expire_interval` (`mm/page-writeback.c`), at a tick every
   `dirty_writeback_interval`: component (e) decides which inodes it takes,
   so a writeback firing is classed by `(D, which inodes are expired)`, and
   the ages in the script are all within a couple of seconds of each other
   unless the test sleeps in the middle of it. A commit-only firing (5 s on
   ext4, 30 s on xfs and btrfs) takes none. Writeback is classed separately
   from commits, and a sleep of 35 s makes every dirty inode expired, so
   `(D, all expired)` is the writeback class of `D`.
2. *Delayed allocation.* A delayed-allocation page has no block until
   writeback; where it lands is the allocator's choice at that moment
   (`ext4_writepages`'s `mballoc`, xfs's `xfs_vm_writepages`, btrfs's
   `cow_file_range`), a function of the free-space state and of every other
   allocation in the same writeback. The WAL is not one (the warm-up
   allocates it and each frame overwrites in place); the files the script
   creates on the cache filesystem (`cache_flush`'s file) are. Their dirty
   states are classed with the allocator state in the key, or, because only
   one such file exists, as one fixed case.
3. *Bio splitting.* The same dirty pages become different bios when the
   file is not contiguous (a page range that crosses an extent boundary is
   two bios). The shape records bio lengths, so a boundary where the WAL's
   dirty run crosses an extent is its own class; the WAL's extents are in the
   recording (`filefrag`, or the log's own sectors).
4. *Journal and log wrap, and space-driven pushes.* A commit that crosses
   the end of the journal ring, or that finds the log under 25% free, emits a
   different shape (`xfs_ail_calc_push_target`, `fs/xfs/xfs_trans_ail.c`;
   `jbd2_log_wait_for_space`). The script writes a few hundred blocks; the
   probe asserts the journal head never wraps and no push is forced.
5. *A commit already in flight.* A firing while an explicit commit runs
   joins it or starts the next one (jbd2's `T_FLUSH`, xfs's CIL in flight). At
   an op boundary after an fsync-op none is running (the fsync waited); a
   boundary after an op that did not wait may find one. The key includes
   "commit in flight" and the kernel-facts test pins when it holds.
6. *The kernel.* Every class table is per kernel version; a new kernel
   regenerates it (section 8), which is what an input change should do to a
   cache key.

The honest status: the argument is from the sources; what turns it into a
guarantee is the generator running both firings and comparing shapes
(section 8), so an equivalence the sources do not give is found by a red
check and not by a lucky run.

## 7. Counts, two firings, and what goes over 100

**Classes, one firing.** Targets are classes of the dirty state at a possible
firing:

| point | classes (full script, per filesystem) |
|---|---|
| op boundaries | at most 21 distinct `(d, e)`, 13 distinct counts of unsynced commits; times the commit-only and writeback firings the filesystem has (2): at most 42 |
| inside commits, model-level | 43 counts of complete unsynced commits with one in flight, times the commit's kind (normal or synced): at most 86 |
| inside commits, filesystem-level (dirty run length in pages) | about 140 |

The first two rows are under 100. **The third is over 100**: the length of the
dirty WAL run inside a commit. russ's rule says that means another approach,
not sampling, and the approach is the one in his message: the length does not
change what a commit emits (section 6: an overwritten page is in no commit's
write set), so it is not a class of the commit-event targets; it is the
domain of the writeback event, whose effect is "persist any subset of the
dirty pages", and that is the model's exhaustive enumeration
(`cachefs_wal.tla`, all subsets, TLC). What the guest test must check about
writeback is not 140 runs but one structural fact: a firing persists a subset
of the dirty pages and nothing outside them, which is the kernel-facts test
of section 8, on the shapes at lengths 0, 1, one extent, and a run that
crosses an extent boundary (the cases of 6.3). If russ wants the 140 lengths
as targets anyway, that is 140 targets per filesystem and the call is his.

**Two firings.** After a firing at `p1`, what the dirty state holds is the
residual `D(p1) \ Persisted(D(p1))` plus what the operations since
dirtied. For the commit-only firing in all three filesystems the WAL's
overwritten pages are in the residual (no commit writes them), and the
metadata part is emptied. So the second firing's class is the product of two
components that do not depend on each other:

- the WAL component `Dw(p2)`, the same with or without the first firing: the
  13 or 21 classes above;
- the metadata component `M(p1 -> p2)`, what the operations in `(p1, p2]`
  dirtied: for this script a handful (the WAL's inode block, the tmp file's
  inode and directory block and bitmaps for `cache_flush`'s file, the
  filesystem's own counters): at most about 4 classes, each a set of
  `(object, kind)` that the generator reads off.

A sequence of firings is then covered by covering each component's classes,
and the number of targets for any number of firings is the number of classes
of one firing plus the product with the (few) metadata classes, not a count of
sequences: at most 42 x 4 = 168 at op boundaries if all products are reached,
which is over 100 in the worst case, and the generator reports how many are.
If the number reached is over 100 the answer is again the model: the
independence of the two components is the model's statement, `FsCommit`
leaves the dirty pages alone.

**Where independence fails**, so that the count goes back to intervals: the
writeback firing (a firing that writes data empties the WAL component, and the
second firing then depends on which pages the first took), and an fsync
inside the script (explicit, so part of the script, not a firing). For
writeback the pair `(p1, p2)` is an interval class: 276 for 24 boundary
points, and covering all of them with runs that each fire at a chain of
points takes about n^2/4, 144 runs, over 100. That is the case for pushing
writeback into the model and checking only its structural facts, as above.

**What happens to the sampling.** Today's test samples subsets in the epochs
it cannot enumerate. In the new design the subsets of the WAL's pages are the
model's (exhaustive), and the guest test judges the states the filesystem
actually produced, all of them when there are at most 64 subsets and, beyond
that, a recorded, labelled compromise (the count of subsets judged against
the count that exist, printed and kept by a test that fails if the compromise
grows), which russ asked to be approached carefully: the
sorted-write order and the content-keyed seed (section 3) are what make the
sample a function of the epoch and not of the run.

## 8. What the guest tests are, and the targets (superseded by 12 to 14)

**A target is a class of dirty state at a firing**, from a generated table,
not a position:

- the **class generator** (C++, host-testable): reads the shapes of
  firings at every boundary (method 2 of 5.2: one short guest run per
  boundary that fires and stops, 23 runs, plus the in-commit positions the
  table needs), groups the boundaries by shape, and writes the table:
  `class id -> (a representative boundary, the boundaries it stands for)`.
  The table is checked in, as the pynfs baselines are;
- a **test that the table is current**: it regenerates the table for the
  current kernel and workload and compares, so a change that splits a class
  fails there, and a table that claims two boundaries are equal when their
  shapes differ fails there too. That test is the proof of "exact, not a
  sample" and it runs all the boundaries (about 23 short runs per
  filesystem, and the in-commit probes at the model level), so it is a
  weekly or per-kernel job, not per commit;
- one **Bazel target per class**, as in the earlier plan but from the table:
  `time_travel = "ext"`, `uml_boots = 2`, the class on `args`. The target
  runs to its representative boundary, fires, takes the crash states of the
  firing's epoch (every subset when at most 64, the labelled compromise
  otherwise), judges each with the oracle, and checks the shape against the
  model's `Persisted(regime, D)`.

Time travel serves up to three disks, named `vda`, `vdb`, `vdc` with no gap
(main 94edb21d9, F1540: `test/qemu/uml_verdict.h:kUmlExtMaxDisks`,
`UmlExtDiskRefusal`; `raw` is an fstype nothing mounts). The test's two
disks are `vda` (the backing, ext4, 64M) and `vdb` (the cache, the
filesystem under test, 320M); the log, replay and copy-on-write devices stay
loops over a tmpfs. Both real disks then complete in virtual time, so the
backing filesystem's flushes cost guest time too (they are not logged, and
they are the test's own business). Its per-disk latencies are the same
constants, so a boundary's position among the two disks' completions is part
of the history and not a choice. The script's disk names (`BACK_DEV`,
`CACHE_DEV`) become the target's, as `guest/lib.sh:disk_kernel_name` already
gives them.
The class is on `args`, so each class has its own
cache entry. The two-boot check (`uml_boots = 2`) compares the guest's
`TT-LOG` lines (epoch table, shapes, verdicts; no salts, UUIDs or digests).

The **kernel-facts tests** the model's rows rest on, one per fact in section
6, in the existing guest-kernel-facts style: an overwrite of an allocated
page joins no ext4 commit; an xfs log force writes no data page; a btrfs
commit writes no delayed-allocation data without `flushoncommit`; the three
filesystems' commits are FLUSH and FUA as read.

## 9. Slice plan (superseded by section 15)

About 800 lines a slice. `guest/sqlite_durability.sh` is 1,020 lines,
`guest/sqlite_durability_lib.sh` 91 and `sqlite_durability_lib_test.cc` 214.

0. **Measure (no commit).** A scratch run of the shell test on a UML ext
   guest with firings at each boundary: the shapes, the guest clock per
   operation, whether `date -s` and the 5 s, 30 s and 35 s sleeps behave.
   Gives the real class counts for section 7 and answers whether the
   independence in section 7 holds. Output to russ with the counts.
1. **The model (about 500 lines of TLA+ and configs).**
   `formal/cachefs_wal.tla`, configurations per regime, known-bug
   configurations (an ext4 whose commit writes overwritten pages must fail;
   a btrfs that persists a frame outside a commit must fail), the README
   section, and the `formal/BUILD.bazel` targets. Red first: the known-bug
   configurations. Nothing else depends on it, so it can land alone.
2. **The state generator in C++ (about 500 lines).**
   `test/qemu/crash_state_sets.{h,cc}`: the sorted-write order, a seed from
   the epoch's contents, a fixed cap, the labelled compromise. Tests first:
   the same writes in any order give the same states; adding an entry before
   an epoch changes none of its states; overlapping writes keep log order.
   Deletes `guest/sqlite_durability_lib.sh` (91) and
   `sqlite_durability_lib_test.cc` (214).
3. **The class key and generator (about 600 lines).** The shape of an epoch,
   the grouping, the table, and the test that the table is current, over a
   synthetic log first (host-only), then over a recorded one.
4. **The kernel-facts tests (about 400 lines of C++)** for section 6's facts,
   on the three filesystems, on UML ext.
5. **The guest test in C++, in two parts (about 800 lines each)**, the
   harness (mount on the log device, traced dcfs, the operations and marks,
   the reference) and the judge (bounds, replay, oracle, self-checks, the
   restart case), on `time_travel = "ext"`. Deletes `guest/sqlite_durability.sh`
   as it goes.
6. **The targets (about 300 lines of Starlark and rows):** one per class from
   the table, `test_needs.txt` rows, and the references in
   `docs/testing.md`, `docs/design.md`,
   `docs/rules/design/power-loss-recovery.md`
   and `formal/README.md`. Deletes `sqlite_durability_test_{ext4,xfs,btrfs}`,
   `sqlite_durability_short_test`, the alias, the `cpus_faster` row and the
   `dcfs_sd_*` command-line words.

Whether the QEMU targets go or one stays as a canary on a real virtio disk is
russ's; this plan assumes they go, because a test whose verdict is not a
function of its key is not one.

## 10. Unverified

- The guest-clock length of the script (an estimate: its disk time is under a
  second at the current latencies, plus a jiffy per 10,001 kernel/user
  switches of one thread, `arch/um/os-Linux/skas/process.c:userspace`, and
  256 ns per clock read, `arch/um/kernel/time.c:timer_read`).
- That `settimeofday` works in a `time-travel=ext` guest, and what a 35 s
  sleep does to FUSE timeouts and dcfs's expectations.
- That the cache images have no ext4lazyinit writes and that no commit wraps
  the journal or forces a push (section 6, items 4).
- That the console is deterministic at this test's volume.
- That the components in section 7 are independent in each filesystem. The
  kernel reading says so; the generator's comparison of "firing 2 alone"
  against "firing 2 after firing 1" is what shows it.
- The run-to-run spread of the recordings (section 0: two recordings that
  differ on ext4 and btrfs).

## 11. Measured (slice 0)

Measured 2026-12-16 on UML `time-travel=ext` guests at main 7cdea8679
(seeded by default, `vda` the ext4 backing disk, `vdb` the cache disk of the
filesystem under test, both served by `uml_time_travel_host`). The probe is
a scratch copy of the recording half of `sqlite_durability.sh` (the same
warm-up and 22 operations, the cache on `dm-log-writes`, no strace, no
judging) with firings added; it and the scratch targets were not committed
(they stay in the session scratchpad under `slice0/`: `sd_probe.sh`,
`BUILD.scratch`, `uml_runner.pin.diff`, the analysis scripts and 414 logs of
the main batch).
A boundary k is "after k operations" (k = 0 is after the warm-up, 22 is
after `cache-flush`), 23 in all. A firing is read from the log between marks;
"shape" is the sorted list of write lengths in sectors with the number of
FLUSH entries and the FUA lengths, adjacent ordinary writes merged ("coalesced",
see 11.1 for why). Every probe ran on all three filesystems; the final
batches were 534 targets, all green, each about 15 s remotely.

### 11.0 What this changes in sections 0 to 10

1. **The script has no natural timer firing, on any filesystem.** Under time
   travel the script takes 0.41 s (ext4), 0.33 s (xfs) and 0.24 s (btrfs) of
   guest clock from the end of the warm-up to the end of `cache-flush`, not
   the estimated 2 s: user space runs in zero virtual time, so only disk
   requests move the clock. The jbd2 commit timer (5 s), the xfs log worker
   and the btrfs transaction kthread (30 s) are all later than the script's
   end. The "timer-made epochs" of section 0 were slowness of TCG; there is
   none to enumerate. Timers matter only as firings we make.
2. **There is no writeback timer in any guest.** `guest/init` runs
   `dirty_writeback_centisecs` set to 0 and `dirty_expire_centisecs` set to
   8640000 (the probe printed them), under QEMU too. R5 and component (e)
   of section 5.1 are
   absent from today's test as well. "Writeback" below is a firing we make
   (11.3), not a timer.
3. **The class key must coalesce adjacent writes** (11.1). The key of section
   5.2 method 2, "the sorted list of (sectors, flags)", is not stable.

### 11.1 Determinism: same seed, run twice

Method: the same target repeated under different names (the name is part
of the key, so each is a real run), stop at op 22, firing `w`, six runs per
filesystem; the recording is the log's entry list. The seeded lines agree in
every run (boot_id, UUIDs, `date`, which reads 1700000000 at start, and the
op table: 145 commits, the same commit count after every operation).

| images | ext4 | xfs | btrfs |
|---|---|---|---|
| host mkfs as today (random UUID and time) | 2 distinct recordings in 6 (4+2) | 3 in 6 (1+1+4) | 2 in 6 (3+3) |
| UUID pinned (ext4 also hash seed and fake time) | 1 in 6 | 2 in 6 (5+1) | 1 in 6 |

What differs, ext4 example: the same 7536 contiguous sectors of dirty WAL
pages written as bios of 2424+1160+2448+1504 in one run and 2128+1456+2128+1824
in another; the virtual clock also differs by 0.01 s in places, and the
`Dirty` counter by two pages at one op. The totals, the FLUSH and FUA
structure and every metadata write agree. On xfs the odd run also differs
in the log record lengths (FUA 5, 6, 2, 4 sectors against others) and in the
first write's sector (104 against 192).

No seeded line differs. The input that does is the host-made image
(`test/qemu/uml_runner.cc:MakeImage`, T8 of section 1.2): the images'
md5 differ in every run on every filesystem (probe: whole-disk md5 of `vdb`
before mount), and pinning the UUID alone gave 6 of 6 identical on btrfs.
Which image byte matters, and why it moves the bio boundaries, is not
established (candidates: the UUID through checksum seeds and hash seeds; the
guest's page layout is not it: the "exec-shield gap" line varies from run to
run with no correlation to the recording). xfs keeps one odd run in six
with the UUID pinned; its mkfs has no fake-time knob here and the cause is
not known.

Consequence for the design: T8 is not harmless. A key that is a function of
the guest history needs pinned images (a UUID, and for ext4 the hash seed
and `E2FSPROGS_FAKE_TIME`, passed by `MakeImage`; xfs unresolved), and the
class key must coalesce adjacent ordinary writes, which survives the
different bio boundaries (the totals did) where the raw sorted list does
not. A unit test of the generator should feed the two splittings above and
require one class.

### 11.2 Timers: when each fires, from the end of a boundary

Method: 70 virtual seconds of `sleep 1` after boundary k, a mark each second
(mode `idle`); no sysctl is touched. The second is the mark after which
the entries appear. `-` is no write at all.

| timer | what fires | seconds after the boundary | what it writes |
|---|---|---|---|
| ext4 jbd2 commit | `kjournald2` at `commit_timeout` | 5 (4 or 5 when an operation held the transaction) | 1 FLUSH, 8-sector FUA, 16 sectors of journal blocks (24 at k=10); nothing when no transaction is running: k = 8, 9, 11, 18, 22 (5 of 23, the fsync and freeze operations) |
| xfs log worker | `xfs_log_worker` | 29 or 30 (30 s after mount), at 59 or 60 where the log was quiet at 30 (k = 8, 22); in a 100 s pilot also 90 | 1 FLUSH and a FUA log record of 2 to 8 sectors; at 60 and 90 the dummy covering records and AG headers (`M@0+1`, `M@1+1`, `M@2+1`) and AIL writes; k = 9, 18: nothing in 70 s |
| btrfs transaction kthread | `transaction_kthread` | 29 or 30 | 1 FLUSH, 8-sector FUA superblock, 320 sectors of tree blocks (64, 64, 96, 96) |
| writeback expiry | none: the guest turns it off | never | - |

No sysctl or sync knob fires exactly one of these timers.
`fs.xfs.xfssyncd_centisecs` and btrfs's `commit=` change an interval;
neither was tried (the sleep fires
the real timer at the real age, which is what the target should do). Only
`vm.dirty_expire_centisecs=1` followed by `vm.dirty_writeback_centisecs=1`
makes the flusher write at once (it wrote the dirty pages at every
boundary that had any); that pair is
the forced writeback of 11.3.

Guest clock per operation (end of one to end of the next, ext4; xfs and btrfs
within 0.01 to 0.02 s): 0 to 0.02 s for the creates, unlinks, rename, chmod,
setxattr; 0.02 s for `wal-writeback`; 0.04 s for `fsync-d3-g1`; 0.03 s for
`sync-point`; 0.08 and 0.06 s for the two `fsfreeze` cycles (0.06, 0.05 on
xfs; 0.02 and 0.01 on btrfs). The resolution is 0.01 s (`/proc/uptime`).
`sync-point` raised the WAL's commit count by one (80 to 81), as a sync point
does; that `date -s` itself moved the daemon's clock was not read directly.

### 11.3 Forced firings, per boundary

Method: at each boundary k the cache was fired in four orders, and the writes
between the firing's mark and a trailing FLUSH read off the log. `c`: the
sleep above (the commit timer, at its natural age). `w`: forced writeback
(the two sysctls), then a FLUSH. `c then w`, `w then c`. The trailing FLUSH
is an fsync of a file that is clean (`clean`, written before the run): one
FLUSH and no write on ext4 and xfs; btrfs issues no FLUSH for a clean file,
so there `fsync` of the block device is used, which adds a constant
8-sector superblock write to every btrfs `w` row. That the ordinary writes of
a forced writeback are in the log only at the next FLUSH is `dm-log-writes`'s
`unflushed_blocks`; the probe therefore always ends a firing with one.

Distinct shapes over the 23 boundaries (estimate in section 7: at most 21
distinct `(d, e)` at op boundaries, at most 42 with the two firing kinds):

| firing | ext4 | xfs | btrfs |
|---|---|---|---|
| `c` (commit-only, natural age) | 3 | 8 | 4 |
| `w` (forced writeback) | 21 | 20 | 20 |
| `c` then `w` | 22 | 23 | 20 |
| `w` then `c` | 19 | 22 | 20 |
| `w` and `c then w` pooled | 38 | 41 | 38 |
| all four, distinct (sequence, shape) pairs, of 92 | 65 | 73 | 64 |

The commit-only classes (ext4):
`[0-7, 12-17, 19-21]` one shape (1 FLUSH, FUA 8, ordinary 16);
`[8, 9, 11, 18, 22]` nothing; `[10]` (1, 8, 8+16). xfs and btrfs in the
table above are in the same form in the logs: xfs has the 2-sector and
8-sector records and the one-off covering shapes at k = 8, 10, 11, 19, 22;
btrfs has 19 boundaries in one shape, k = 4 split by the 29/30 boundary
(FLUSH at 29, FUA at 30), k = 10 a smaller commit, and 9 and 18 nothing.

Against the estimate:

- **The writeback firing matches the count of the WAL dirty run for ext4
  exactly**: 21 distinct shapes, the sector totals 120, 480, 232, 392, 192,
  720, 832, 936, 112, 0, 360, 40, 200, 32, 160, 160, 56, 96, 0, 104, 984,
  1096, 1144 for k = 0 to 22: the 21 distinct `(d, e)`, with k = 9 and 18
  (both 0) and k = 14 and 15 (both 160) the pairs. xfs gives 20 and btrfs 20
  (each loses the same coincidences).
- **A commit-only firing is not classed by the WAL**: 3 (ext4), 4 (btrfs)
  classes at 23 boundaries, because no commit writes an overwritten WAL page
  (ext4: ordinary writes only the 16 sectors of journal blocks; none of the
  1144 dirty sectors). That is the section 6 argument, measured. xfs has 8
  classes, but they are the log record's size (2 to 8 sectors), not the
  WAL (11.4).
- **Not independent, so the two-firing count is not "classes of one firing
  plus a product of few metadata classes".** The second firing's shape
  depends on whether the first happened, and by more than a few classes:
  ext4: `w` after `c` is `w` alone plus 8 sectors at every boundary where
  the commit fired (0 at k = 8, 9, 11, 18, 22, and 24 at k = 15): the
  checkpoint buffers a commit presumably leaves dirty in the bdev's page
  cache are what writeback then writes (component (c) of 5.1, here as written by
  writeback and not by a commit). xfs: `w` after `c` is 106 to 120 sectors
  larger at k = 0 to 7, 64 to 72 larger at k = 12 to 17, 20 and 21, and 0 to
  32 larger elsewhere; the log worker's covering and AIL writes presumably
  dirty buffers that writeback then writes. btrfs: `w` alone writes the
  delayed tree blocks (four 64-sector writes) that the commit would have
  written; after `c` it writes 120 sectors fewer, and `w` then `c` writes
  them first. So on btrfs a writeback
  is not a data-only event, and the model's `Writeback` step ("in btrfs only
  at a transaction or log-tree commit") has to say that dirty tree blocks
  and data are written without the superblock commit, with no effect on the
  recovered file until the commit.
- All four sequences together are 64 to 73 distinct shapes per filesystem at
  op boundaries: under 100, but not the 21 or 42 of the estimate, and the
  distinct sequences multiply with a third firing.

### 11.4 Inside a commit (reachable with no code change)

A firing between two syscalls of one operation needs the daemon held there.
That is strace attached to the daemon after the warm-up, with `-f -p`,
`-e trace=pwrite64` and `-e inject=pwrite64:delay_enter=N:when=M`: it holds
the dcfs thread at its M-th
`pwrite64` for N microseconds (virtual under time travel), the shell's
operation blocks on it, and a background loop marks the log each second and
prints the WAL's `frames`, `commits` and `beyond` (`crash_states wal-info`,
frames past the recovered ones) from the page cache. M = 1 to 40 at the
fifth operation (`create-d3-f1-f4`, 28 commits) gave 26 distinct WAL
positions (103 to 122 frames, commits 27 to 32, 0 to 9 frames beyond the last
commit; M and the position advance about two to one: apparently two `pwrite64`
calls per frame). Per filesystem, 40 runs each:

| firing at those 40 positions | ext4 | xfs | btrfs |
|---|---|---|---|
| commit-only (a hold past the timer): distinct first-firing shapes | 1 (1 FLUSH, FUA 8, 16) | 2 (FUA 8 in 11 runs, FUA 2 in 29) | 1 |
| forced writeback, then the timer's commit: distinct shapes | 22 | 30 | 22 |

So inside a commit: on ext4 and btrfs the commit-only firing is one class
whatever the position, which is the claim of section 7 (the dirty run's
length does not change what a commit emits), measured over 26 positions and
three commits. The forced-writeback firing changes with the dirty run, by 8
sectors about every second `pwrite64` (a frame is 4120 bytes, so some
frames add a page and some do not): 22 shapes for 19 frames, about one per
frame, That is consistent with the estimate of about 140 distinct lengths over
the script's 331 positions, which is over 100; it was not measured over
the whole script. xfs has 30 shapes in the
same 40 positions: 2 or 8 sectors of log record in the commit-only firing
without a monotone relation to the position (8 at M = 1, 15, 18, 19, 20, 23,
24, 26, 37, 39, 40 and 2 elsewhere), i.e. a component of the dirty state
that is not the WAL (the CIL's inode timestamp and size items, component (b)
of 5.1) and that the `(d, e)` key does not see.It is a second axis of
classes on xfs that the generator finds only by firing.

Not measured: inside a commit at the other operations, and `fsync`-held
positions (an fsync is one `fdatasync`, a different syscall to hold); both
are the same probe with another `inject=` and another operation.

### 11.5 What breaks the equivalence argument, and what holds

Holds, measured: a commit emits no overwritten WAL page on ext4 and btrfs
(one class over 23 boundaries and over 26 positions inside a commit; ext4
writes 16 sectors of journal blocks at a boundary with 1144 dirty WAL
sectors); a forced writeback is classed by the dirty run (21 classes on
ext4, as predicted); under time travel nothing fires by itself in the
script.

Breaks, or needs a change to the plan:

1. **The key.** The raw sorted `(sectors, flags)` list is not a function of
   the guest's history across runs (11.1): coalesce adjacent writes in the
   key, and pin the host images or the class table will differ per run.
2. **Independence of two firings (section 7) does not hold.** The metadata
   part of the second firing depends on the first: +8 sectors on ext4 where
   the commit fired, +64 to +120 on xfs, -120 on btrfs. That is not a
   product of the WAL classes with a few metadata classes but a coupling
   through (c): the pairs `(c, w)`, `(w, c)` are their own classes, which
   the measurement shows are still under 100 per filesystem at op boundaries
   (64 to 73 of 92 sequence-shape pairs) and which grow with each firing.
   The model-side answer (writeback is a nondeterministic step, so no
   enumeration) is unaffected, but the guest check "firing 2 alone against
   firing 2 after firing 1" will find a difference on every filesystem, so
   the kernel-facts test must compare the WAL part only, not the whole shape.
3. **xfs's class has a second axis** (log record size, 11.4) that does
   not follow the WAL position; the generator must key on it.
4. **btrfs's writeback is not "nothing until a commit"** (11.3): it writes
   tree blocks and data, unreferenced until the commit.
5. **Five boundaries on ext4 fire nothing** (the estimate was two): after an
   fsync or freeze there is no running transaction, so the commit timer is
   unarmed, and the class "no firing" has 5 members on ext4 and 2 (k = 9,
   18) on xfs and btrfs.

Unverified after this slice: which byte of the image moves the bio
boundaries; the remaining xfs nondeterminism with a pinned UUID; that
`date -s` in the guest moves the daemon's sync point clock directly;
a firing inside a commit at operations other than the fifth, and inside an
fsync; the forced-writeback firing's effect with a transaction already
running at the moment of the sysctl (all were measured at quiescent
boundaries plus the held-operation runs above).

## 12. How a target is made now: a cut (2026-12-17)

Revision after main gained the pieces a guest test needs: `time-travel=ext`
guests with up to three virtual-time disks, schedule selectors
(`disk D read|write|flush K`, `test/qemu/request_selector.h`), a volatile
write cache with `cut at SEL keep {disk D write K [sectors A-B ...]}` (the
ext note, "Write cache and cut, b1"), and a reboot from the cut images
(`uml_boots = 2`, `ArmCut()` in `test/qemu/guest/cut_arm.h`, `panic_on_warn`,
the ext note's "Reboot from the cut, b2").

Caveat on what was read. The main this revision starts from (465f90477)
has b1 and does not have b2: no `cut_arm.h`, no `time_travel_cut_test_uml`,
no "Reboot from the cut" paragraph, and the b2 commit named in the brief
(cdfbf347d) is not an object in the main repository. Everything below that
rests on b2 (the arm call, the second boot, the marker the guest prints
before the cut) is from the brief and is to be checked against b2 when it
lands. Everything on selectors and the cut rule is from
`test/qemu/request_selector.h` and the ext note.

### 12.1 The pipeline that goes, and the one that replaces it

Today (sections 1 and 3): dm-log-writes records a QEMU run,
`crash_states log-list` turns the log into entries, `epoch_states` (awk)
picks subsets of each epoch, `crash_states log-apply` writes a subset onto
a snapshot, the filesystem is mounted, the database copied out, `wal-info`
and `db-fingerprint` read it, the awk `oracle` looks the fingerprint up in a
table of reference states, and `judge_summary` totals the verdicts over
thousands of states in several worker processes.

A target now is one cut, one reboot and one verdict:

1. **Boot 1.** A guest program (a C++ binary in the image, Main's
   `guest_binary` form; no shell) mounts the cache disk and starts dcfs over
   the backing disk, both virtual-time disks (`vda` the backing, `vdb` the
   cache). It runs the script's operations up to the class's op boundary, or
   holds an operation inside a commit, makes the class's firing (12.3), and
   calls `ArmCut()`. The guest blocks in syscalls and never spins: under ext
   a busy loop hangs the guest, because only requests and timers move the
   clock.
2. **The cut.** The schedule carries `cut at SEL keep {...}`. SEL is the
   request that ends the history (12.2); the keep-set names exactly the
   class's surviving unflushed writes, projected onto 512-byte sectors
   (12.4). The host writes both images as persisted data plus the kept
   writes and ends the run (exit 3); there is no recording to replay.
3. **Boot 2** (`uml_boots = 2`). The same program, told by the image it
   finds that this is the second boot, mounts the cut cache disk (the
   filesystem's own recovery runs: journal replay, log recovery, tree
   root), starts dcfs over the cut backing disk, and judges.

What the judge checks in boot 2, in the order of the failures, replacing
the awk oracle and `judge_summary`'s outcomes (ok, lost, none, nomount,
noopen, error):

- the cache filesystem mounts (was `nomount`);
- dcfs starts: its own recovery runs, and a start that refuses is a failure
  with dcfs's status text (the old replay judged the database a mounted
  copy held and started dcfs only in its restart case);
- the cache database opens and `PRAGMA integrity_check` is `ok` (was
  `noopen`);
- the database's fingerprint is the reference state after some commit `j`
  (the old `fingerprint`, ported from `crash_states db-fingerprint`, and the
  reference built by `wal-truncate`; no commit is "none");
- `j` is allowed by the model for this class: at least the lower bound (the
  last commit made durable at the cut, which is the model's `dbOpts`
  lower end and `CrashSound`'s `opts`) and at most the last commit written
  at the cut (was `lost` and the `upper` check: "a state that holds a
  commit from after the crash"). For a class whose model outcome is one
  commit, `j` must be that commit: this is the check that a firing
  persisted no more and no less than the model allows, and it is exact
  where the old one was a bound;
- through the mount, a read of every file the script made returns the
  backing's content or the backing's error, never the cache's stale or
  invented bytes (`CacheNeverWrong`, which the old test never reached
  because it judged the database and not dcfs).

A failure prints the class id, the selector, the keep-set, the recovered
commit and the allowed set. One class is one verdict, so the totals
(`STATES`, `VIOLATIONS`) and the workers go: `judge_summary.h`, the
`testutil judge-summary` command and the awk library are deleted (12.5).

The old self-checks (a forged WAL that loses commit `j`, a test that the
oracle can fail) become host-only unit tests of the ported library and one
guest class that keeps a gap by construction (12.3), so the verdict code is
shown able to fail.

### 12.2 Finding K: the selector for each class

A selector counts per disk and kind since boot, from 0, in the guest's
submission order. The guest cannot read these counts. The source of truth
is a recording run, which is the same target on the same seed with no `cut`
rule, in which the host prints, for each request, its disk, kind, K and the
guest marker most recently printed. The program prints a marker line at
every point a class needs (op boundary k, "frame f of commit c held",
"firing c done", "firing w done") before it makes the next request, and the
recording gives, for each marker, the K of the first request after it, per
disk and kind. Boot 1 is deterministic given pinned images (11.1) and the
seed, so a K read from one run is the K of every run of that target.

That the host prints this log is not verified: `time_travel_trace.h` keeps
the last 32 messages and says it decides no verdict, so the full request log
is new work, in slice 4 (15). It is not a second mechanism for the guest:
the log is host output only.

The table is generated and checked in, as the pynfs baselines are:
`class id -> (marker, firing, selector, keep-set, allowed commits)`. A test
regenerates it from a recording run per filesystem and compares, so a change
of kernel, dcfs, script or image that moves a K fails there and not as a
wrong cut. The class targets refuse to pass on a stale K by two checks that
cost nothing: the guest prints the marker the cut must follow, and the
program checks, in boot 2, that the marker is the last line boot 1 printed
(the "marker before the cut" of b2); and the selector's request must be of
the expected kind (the host's exit-3 line names the request it cut at, which
a test compares with the table's kind).

Which request selects the cut, by firing:

| class | SEL | keep-set |
|---|---|---|
| after a sync (the durability guarantee) | the `flush` after the fsync's writes: `disk 1 flush K` | none of the volatile writes; and, in a second class, every write completed before the flush was submitted |
| a commit firing (timer, 12.3) | the FUA superblock or log-record write of the commit (`disk 1 write K`) | the commit's own writes (journal blocks, log record, tree blocks) in one class, none in the other |
| a writeback firing | the `flush` that ends the firing | the class's survivors of the dirty WAL run (12.4) |

A FUA write reaches the device as a write and then a flush (v6.18
`virtio_blk.c`; `request_selector.h`), so "the commit's FUA write" is the
`write` K and the cut at the next `flush` K' is the same disk history with
the write submitted: both selectors are in the table, because a cut at the
write (the write still in flight, its sectors tearable) and a cut at the
flush (the write complete, not persisted) keep different sets.

### 12.3 What a class is, under the cut

A class is a triple of a dirty state, a firing and a survivor class.

- **Dirty state.** Section 5 stands: `(d, e)` of the WAL at the point
  (the last durable commit and the last written) plus the filesystem's open
  metadata. A point is an op boundary (23, 21 distinct `(d, e)`) or a held
  `pwrite64` inside an operation (11.4).
- **Firing.** Nothing is persisted by itself in a guest (11.0), so the
  guest makes the event. `c`, the commit timer, by a virtual sleep of the
  filesystem's interval (5 s on ext4, 30 s on xfs and btrfs). `w`, forced
  writeback, by the pair `vm.dirty_expire_centisecs=1` then
  `vm.dirty_writeback_centisecs=1`, then a flush. `s`, a sync: the
  script's own fsync, sync point or freeze. A sleep is a virtual-time call
  and is fine under ext; it is a blocked syscall and not a spin.
- **Survivor class.** What of the volatile writes at the cut survives. 12.4.

Two firings (`c` then `w`, `w` then `c`) are not classes of their own. Slice
0 (11.3, 11.5 item 2) found a second firing's shape depends on the first by
a metadata part (+8 sectors on ext4, +64 to +120 on xfs, -120 on btrfs),
which a keyed class would count as 41 to 45 more shapes per filesystem. That
part is the filesystem's checkpoint list, which is recovery the filesystem
owns (xfstests'), and the dcfs property rests on the WAL part alone: the
model's `FsCommit` leaves dirty WAL pages alone. So the key is the WAL
component of the dirty state and the firing; the pairs are one kernel-facts
test per filesystem (15, slice 7) that compares the WAL part of the second
firing alone against after the first.

### 12.4 The survivor classes, and the sectors

The device tears at 512 bytes. `cachefs_wal.tla:PageChoices` mixes a page's
two pieces independently, which lets a frame's first piece come from one
write and its second from another; and the WAL's frames start at
`32 + 4120 * (k - 1)`, so frame boundaries fall inside sectors (4120 mod 512
is 24). The model therefore allows states a sector-atomic disk cannot make,
and the generator never asks the cut for one: it projects each survivor
class onto sectors by this rule, and a class whose model state has no
sector-aligned image is dropped from the targets and left to the model.

For a dirty WAL run of `u = e - d` unsynced commits the model's outcomes are
the commit indices `d .. e`. A sector-atomic disk makes these survivor
classes of the run:

- `none`: no dirty WAL sector survives; recovery lands on `d`.
- `all`: every dirty WAL sector survives; recovery lands on `e`.
- `prefix j` (`d < j < e`): the sectors up to and including the one that
  holds the last byte of commit `j`'s last frame. The sector that holds the
  boundary may also hold the start of the next frame's header; that frame's
  body is then missing, so its checksum fails and recovery stops at `j`.
  The class is expressible exactly when a prefix of sectors ends there,
  which it always does; it is the same outcome as the model's.
- `torn`: `prefix j` plus one sector of frame `j + 1`'s body: recovery
  stops at `j`, by a failed checksum.
- `gap`: `prefix j` with one earlier sector removed. That is a frame's
  first piece or second piece lost under a later frame that kept: recovery
  stops before the removed frame. This is the class "no commit survives an
  earlier lost one" the old script's `dirty_valid` and its self-check were
  for.

The write masks come from the host's view of the writes: the cut's keep-set
names a write by K and its sector ranges, and a dirty WAL run is written as
a few bios (11.1: 2424+1160+2448+1504 sectors in one run, 2128+1456+2128+1824
in another). A bio merged by the guest's writeback into one write cannot be
split by version: the block level sees one write of many frames, whose
contents are the page cache's at that moment. So versions the guest wrote
over each other before writeback (a frame page rewritten by two commits) are
one version on the disk; the states between them are model-only. The
generator reads each write's content back out of the recording's final
image, so a class names only versions the disk saw.

### 12.5 The counts under the cut

Estimated, from the shape counts of 11.3 and the survivor classes of 12.4;
not measured under a cut. Slice 3's generator prints the exact counts and a
test fails when a filesystem is over 100. "Empty" shapes (a firing that
writes nothing) are one class each: ext4 has 1 (the `c` firing at the five
boundaries that fire nothing), xfs 1, btrfs 1 (k = 9 and 18); the `w`
firing's empty shape is the dirty run of length 0.

Recommended key: survivor classes `none` and `all` only per dirty state
(two cuts of one firing), the rest model-only.

| kind | ext4 | xfs | btrfs |
|---|---|---|---|
| op boundaries, `c` firing (shapes 3, 8, 4; non-empty shapes x 2 + the empty one) | 5 | 15 | 7 |
| op boundaries, `w` firing (shapes 21, 20, 20; non-empty x 2 + 1; btrfs: with and without the superblock) | 41 | 39 | 40 |
| after a sync (the fsync, sync-point and two freeze operations; the cut before and after the flush) | 6 | 6 | 6 |
| inside commits, `c` firing | 0 (one shape) | 0 (its second axis is in the 8) | 0 |
| inside commits, `w` firing: one position per structural kind (run of 1 page, a frame whose end falls in a page, a run that crosses an extent) x 2 | 6 | 6 | 6 |
| two firings | 0 | 0 | 0 |
| total | 58 | 66 | 59 |

Per kind, in the words of the brief: op boundaries 46 (ext4), 54 (xfs), 47
(btrfs); inside commits (writeback and commit firings) 6 each; sync points
6 each. Writeback and commit firings are the two rows of the boundaries
(`w`: 41, 39, 40; `c`: 5, 15, 7).

**Torn and lost writes: russ's ruling (2026-12-17).** Asked how torn and
lost-in-the-middle writes should be covered, russ asked "What value does
doing every position as a target give us?", was told that recovery decides
per frame (salts and the checksum chain), so a tear at any offset inside a
frame of one kind runs the same path, and that the model already checks
every position; and answered "Ok, I agree with your recommendation." So:

- Every position of a tear or a lost sector is the model's (cachefs_wal,
  `PageChoices` projected onto sectors, slice 1).
- The guest gets one target per distinct recovery path, per filesystem
  that tears (ext4 and xfs; btrfs does not, `Tears` is false):
  1. a torn frame header: the frame fails its salt or checksum check;
  2. a torn payload under an intact header: the checksum fails;
  3. a torn commit frame: the commit before it survives;
  4. a frame whose header straddles a sector boundary (frames are 4120
     bytes, so 4120 mod 512 = 24 puts headers across sectors);
  5. a lost middle sector under later frames that kept (`gap`): recovery
     stops at the gap and ignores the valid frames after it. This is also
     the failing-by-construction self-check of 12.1, so it is not a
     sixth target.
- The totals become about 63 (ext4), 71 (xfs) and 59 (btrfs), under the
  canary. The generator's count test still fails a filesystem over 100.

The other two counts over 100 stay the model's and are not targets: every
`prefix j` at every point (about 360; the model's exhaustive enumeration,
with prefixes `d` and `e` as the two cuts of each firing above), and the
dirty run's length inside commits with the pair sequences (about 140, and
64 to 73 shapes; over 100 only if keyed, and neither is keyed).

### 12.6 What is deleted

All of it goes with slice 8, after the targets pass:

- `test/qemu/crash_states.c` (1,431 lines) and `crash_states_test.cc`; the
  WAL and database readers (`wal-info`, `wal-truncate`, `db-fingerprint`,
  `wal-commits`) are ported first, in slice 2, to a C++ library the program
  and its host tests share; the log, apply, range-image, range-diff,
  cross-check and `copy-sparse` commands are not ported;
- `guest/sqlite_durability.sh` (1,020 lines) and
  `guest/sqlite_durability_lib.sh` (91), with
  `sqlite_durability_lib_test.cc` (214), and its BUILD entry;
- `test/qemu/judge_summary.{h,cc}`, `judge_summary_main.{h,cc}`, the
  `testutil judge-summary` command (`tools/testutil.c`) and its line in
  `tools/BUILD.bazel`;
- the QEMU targets `sqlite_durability_test_{ext4,xfs,btrfs}`,
  `sqlite_durability_short_test`, the alias `sqlite_durability_test`, the
  `cpus_faster` row, the `dcfs_sd_*` command-line words, and the
  dm-log-writes, snapshot and copy-on-write devices the script made;
- `sqlite_rootfs_test.py` only if nothing else uses it (to check at the
  time; it is named for the rootfs, not the script);
- the `docs/testing.md` rows and the references in `docs/design.md`,
  `docs/rules/design/power-loss-recovery.md` and `formal/README.md`.

## 13. What the cut cannot reach, and what covers it

- States between versions the guest merged into one write (12.4): the
  model, which is exhaustive over page pieces.
- States that need a tear inside a sector: the device does not make them.
- Orders of completion: the cut keeps a set, and completion order is the
  controller's (writes complete at kick time plus a constant), so the order
  of a keep-set's writes is fixed. A later write to a sector wins as on a
  disk, so the host's "completed ones in completion order, then in flight"
  is the disk's rule.
- The 100-count canary: counted in 12.5 before building; slice 3 makes the
  count a test.

## 14. Risks that need the first slice to answer

- Boot 2's mount on a cut image must be deterministic: the same cut gives
  the same recovery (the two-boot check, `uml_boots = 2`, compares what boot
  2 prints; pinned images, 11.1, are a precondition, and xfs's one-in-six
  with a pinned UUID is open).
- The firing `w` leaves the filesystem's own state unchanged on re-run:
  slice 0's measurements were at quiescent boundaries; a held operation
  with a running transaction is measured only at the fifth operation.
- A cut inside an fsync's flush (a write racing its own flush on one disk)
  is not visible to the guest (ext note, selectors paragraph): the classes
  of "after a sync" are the cut at the flush and the cut at the next
  request, not a cut inside it.
- b2 (12.1) is read from the brief.

## 15. Slice plan

About 800 lines a slice, model or test first, each a C++ guest test on the
`//test/env` aliases with no new shell; the guest program is a
`guest_binary` of `qemu_cc_test`. Slices 1, 2 and 4 are independent and run
in parallel; 7 runs in parallel with 5 and 6.

1. **Model: the sector projection and the class outcomes (about 600
   lines of TLA+ and configs).** In `formal/cachefs_wal.tla`: the frame's
   byte range to sectors, `SectorWalImages` (the images a sector-atomic
   disk makes, a subset of `WalImages`: a checked property), and
   `Allowed(d, e, class)`, the commit set recovery may land on for each
   survivor class of 12.4; configs per regime and a known-bug config whose
   allowed set is wrong (red first). Output: a checked-in table of allowed
   sets for `u = 0 .. 43` that slice 3 reads. Parallel with 2 and 4.
2. **The WAL and database library in C++ (about 700 lines).**
   `test/qemu/wal_image.{h,cc}`: `wal-info`, `wal-truncate`,
   `db-fingerprint`, `wal-commits` ported from `crash_states.c` with the
   frame-to-sector layout (12.4) and the reference-state table; host tests
   first, ported from `crash_states_test.cc`, plus the 4120-versus-512
   cases (a frame boundary inside a sector). Parallel with 1 and 4.
3. **The class generator (about 700 lines).** Needs 1 (allowed sets) and 2
   (layout). From recordings (a log of requests and markers) to the class
   table: coalescing of adjacent writes (11.1), shapes, the survivor classes
   as `keep {...}` text, the count per filesystem and kind (12.5) with a
   test that fails over 100, and the "table is current" test. Host-only,
   over a synthetic log first.
4. **Pinned images and the request log (about 500 lines).**
   `MakeImage` with a fixed UUID, ext4's hash seed and fake time; the xfs
   residual (11.1) found or ruled out; and the host's per-request log
   (disk, kind, K, last marker) that slice 3 reads. A test: the same
   target twice gives one request log (`uml_boots` comparison). Parallel
   with 1 and 2.
5. **Guest program, boot 1 (about 800 lines).** Needs 4 and the table's
   format from 3: mount, start dcfs, the 22 operations as functions with
   markers, the three firings, holds inside a commit, `ArmCut()`. One
   gtest per firing before the judge exists: the cut happens at the
   expected request (the host's exit-3 line).
6. **Guest program, boot 2: the judge (about 800 lines).** Needs 2 and 5:
   mount, dcfs start, integrity, fingerprint, allowed set, the read through
   the mount (12.1), and the failing-by-construction gap class. Test first:
   a forged cut whose recovery is wrong must fail.
7. **Kernel-facts tests (about 500 lines).** Parallel with 5 and 6, on the
   three filesystems under ext: an overwritten page joins no ext4 commit,
   an xfs log force writes no data page, a btrfs commit writes no
   delayed-allocation data, `w` after `c` differs from `w` alone by
   metadata only (12.3).
8. **Targets, rows and deletion (about 300 lines and the deletions of
   12.6).** One `qemu_cc_test` per class from the table (on `args`, so each
   has its own cache entry; `time_travel = "ext"`, `uml_boots = 2`),
   `test_needs.txt` rows, docs. Last.

Order: 1, 2, 4 in parallel; 3 after 1 and 2; 5 after 4 and 3's format;
6 after 2 and 5; 7 any time after 4; 8 last.
