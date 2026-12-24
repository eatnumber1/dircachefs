# What a sync point costs, by scheme: measured

Row F2014, for the fsync scheme of row F3061
([design](sync-timer-design-2026-12-23.md)). Main, 2026-12-23.

`//test/qemu:sync_point_cost_test` counts the requests at the disk
(`block_bio_queue`), on Linux 6.18, three runs a cell. The guest's disk is a
file on a host, so its times say nothing about a real drive, and are left out:
the counts are the result. `N` new files of 4 KiB in one directory, or `N`
files with only a chmod, each opened by its handle, one at a time, as dcfs
does. `N` = 10,000 below; 1 and 100 scale as expected.

## After the kernel has written back and the filesystem has committed

This is what a sync point meets once the timer waits for the kernel.

| Backing | Scheme | Empty flushes | Everything else |
|---|---|---|---|
| ext4 | `sync_file_range` of each written file, one `fsync` of the root | 0 | 0 |
| ext4 | `syncfs` | 1 | 0 |
| ext4 | `fsync` of each file | 10,000 | 0 (8 sectors with the old test write) |
| xfs | `fsync` of each file | 10,000 | 0 |
| xfs | `syncfs` | 0 | 0 |
| btrfs | either scheme below, or `syncfs` | 0 | 0 |
| all | `fsync` of each directory | 0 | 0 |

With every inode dropped from memory first, the per-file calls have to read:
xfs 316 requests (10,033 sectors), btrfs 235 (about 7,500), ext4 none, because
jbd2 still holds the inode table's buffers until it checkpoints them.
`syncfs` never reads. The drop is proved by the kernel's inode count
(`/proc/sys/fs/inode-nr`), which must fall, and is printed with each cell.

## Right after the change

This is a sync that a program asks for, before the kernel has written.

| Backing | Scheme | Flushes | FUA | Commits | Sectors, new files | Sectors, chmods |
|---|---|---|---|---|---|---|
| ext4 | ranges, one `fsync` of the root | 1 | 1 | 1 | 85,608 to 85,624 | 5,040 |
| ext4 | `syncfs` | 1 | 1 | 1 | 91,184 to 91,248 | 10,048 |
| ext4 | `fsync` of each file | 10,082 | 10,082 | 10,000 | 488,120 to 488,168 | 5,040 (10,000 flushes) |
| xfs | `fsync` of each file | 10,001 | 10,000 | 20,000 log forces | 264,907 | 6,432 (1 FUA) |
| xfs | `syncfs` | 2 | 1 | 2 log forces | 87,660 | 6,432 |
| btrfs | A: `fsync` of each file, `START_SYNC`, `WAIT_SYNC`, `START_SYNC` | 10,001 | 10,001 | 2, and 10,000 log syncs | 2,755,624 to 2,755,688 | not used |
| btrfs | B: ranges, `START_SYNC`, `WAIT_SYNC`, `fsync` of each file, `START_SYNC` | 1 | 1 | 1 | 104,408 to 104,472 | commit alone: about 15,600 |
| btrfs | `syncfs` | 1 | 1 | 1 | 128,728 to 129,368 | about 15,700 |

Nothing followed the last `START_SYNC` in any cell. On a filesystem that other
programs use, it commits their transaction too: one more commit a point.

## What the numbers decided

- ext4: the ranges and one `fsync` of the root. No test write: it was what
  cost.
- xfs, and any filesystem dcfs has no choices for: an `fsync` of each changed
  file and directory, at one empty flush for each regular file. An `fsync` of
  the last changed directory alone would have been free, and wrong: it forces
  the log only as far as that directory's own change (`xfs_log_force_inode`,
  v6.18), and a written file's size may be logged after it.
- btrfs: order B. In A, each `fsync` writes its own log tree.
- dcfs should keep a descriptor of what it will have to sync, where it can.

## How the state after writeback is reached and proved

By events, no sleep, and not by `syncfs`, which forces what the timers would
leave. A new value written to `vm.dirty_writeback_centisecs` wakes the
flushers; the trace shows whether a `wb_workfn` was queued by that write, and
the test waits for its end, or for nothing if there was none. The filesystem
commits by its own timer (`commit=1` from the mount, never changed: a remount
calls `sync_filesystem` on btrfs, `btrfs_reconfigure`, which would put a
`syncfs` inside the settling; xfs's log worker, whose period is a sysctl put
back with the run already queued awaited). Passes repeat until one queues no
request, and two more passes are idle, with `Writeback` and the in-flight
count at zero. The first run of this test remounted to `commit=3600` before
the window; it was run again without, and no number changed. `Dirty` need not
reach zero: ext4 keeps about 20 KiB of journalled metadata until a checkpoint,
btrfs 32 KiB of tree pages. The same counters show the I/O of the other state
in the same boot, so a zero is a real one.

## Not measured

A real drive; whether an empty flush wakes a sleeping one; the newest kernel
(row F3051) and 6.12 for the costs. That one `fsync` of an unchanged root makes
an append durable on ext4 is `kernel_facts_ext4_append_test`, on all three
kernels, by a power cut; dm-flakey keeps every completed write, so it would not
show a missing flush.
