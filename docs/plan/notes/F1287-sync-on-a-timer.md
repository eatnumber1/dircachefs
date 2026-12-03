# Sync on a timer, not on the next request

Preserved from the HTML page published on claude.ai as of 2026-12-02
(row F1345).

dcfs -- row F1287 -- proposal for russ -- 2026-12-01 -- Brooks

Today, dcfs syncs the backing when a request arrives after the sync
interval has passed. After a change followed by quiet, that request can be
a read the cache answers by itself, and the sync then spins up a disk that
had gone idle. This page proposes a real timer, armed by the first change,
that syncs while the disk is still spinning from the kernel's own
writeback.

Sources: the TLC model counts of F1287(a) (lane-93 `d04cf6c24`, with
Hamming, counted on the model from before 25.28g), the kernel event
research of F1287(c) (lane-95 `f4e60ad13`, with Hamming), and the
fixed-window measurements of F1287(b) (lane-92, unverified). Spin-ups at
the 10 and 20 minute thresholds come from the 25-minute-tail run of
2026-12-02 (lane-92, 21 targets, one run per cell, not yet reviewed).

## What happens today

There is no timer. `DirCacheFS::MaybeSyncNow` (`dcfs/dir_cache_fs.cc`),
called from `fuse_ops.cc` on every FUSE request, checks whether
`--sync_interval_sec` (default 5 s) has passed since the last sync. If it
has, and `SyncDue` holds (a mutation's dirty row, or an atime-only row
older than the dirtytime expiry), it runs the backing sync
(`backing::SyncBacking`) and marks the cache's durable point due after the
reply (25.28b).

So the sync happens at the first request after the interval, whatever that
request is. Two consequences follow:

- **An unneeded spin-up.** A change, then quiet longer than the disk's idle
  timeout, then a `stat` the cache answers alone. The kernel has long since
  written the change. The disk has gone idle with dcfs's rows still dirty,
  and the stat wakes it for a flush and a commit. The model shows exactly
  this trace (request, light load: `spin_dcfs` = 1, `NoIdleDirty`
  violated).
- **An unbounded dirty set.** Rows stay dirty until some request arrives,
  which may be hours later. A crash in that time costs a larger re-read.
  That is not a correctness problem, but it is the bound you wanted the
  interval to give.

This is what you meant to avoid: "The fact that request got transformed
into a write-and-spinup-on-the-next-read is definitely not correct."

## The proposal

1. **The first change arms a timer.** When the dirty set goes from empty to
   non-empty, dcfs arms a one-shot timer on `CLOCK_MONOTONIC`. While
   nothing is dirty, nothing is armed and the daemon never wakes.
2. **It fires one writeback age later.** The age comes from the backing's
   own documented settings, read at start, the way the atime expiry is read
   from `dirtytime_expire_seconds` today:
   - ext4: the larger of the journal commit interval (the `commit=` mount
     option, 5 s by default) and `vm.dirty_expire_centisecs` plus
     `vm.dirty_writeback_centisecs` (30 s + 5 s);
   - xfs: `fs.xfs.xfssyncd_centisecs` (30 s) and the same vm settings;
   - btrfs: the `commit=` mount option (30 s) and the same vm settings.

   Plus a small margin. On defaults that is about 35-40 s.
3. **The sync point is 24.8's fsync_known.** The probe, then an fsync of
   each dirty object, and no `syncfs`. The cache's durable point and the
   25.28 WAL checkpoint move to the same timer.
4. **Requests trigger nothing.** `MaybeSyncNow` goes away. A read the cache
   answers makes no backing syscall at all.

**Is it the same timer?** It replaces the interval check rather than adding
a second one. `--sync_interval_sec` would no longer be needed: the interval
comes from what the backing reports, as the knobless rule wants. Removing
the flag is your call.

**Why `CLOCK_MONOTONIC`?** It stops during suspend, as the kernel's
jiffies-based writeback ages do, so the timer stays in step with the kernel
across a suspend. `CLOCK_BOOTTIME` would fire right after resume, ahead of
the kernel. Clock sets don't move it.

## Why a timer and not something smarter

The ideal wake-up is the kernel's own writeback completing. F1287(c)
looked for a way to hear that:

| Signal | What exists | Usable? |
|---|---|---|
| ext4 journal commit | Only the `jbd2:jbd2_end_commit` tracepoint. Tracepoints are not a stable ABI (`Documentation/bpf/bpf_design_QA.rst`). Four ext4 paths make data durable without that tracepoint firing, fast-commit fsync among them. | no |
| xfs log | `xlog_iclog_callbacks_done` fires even when idle, from log covering every 30 s. No documented API. | no |
| btrfs transaction | `BTRFS_IOC_WAIT_SYNC` with the *running* transaction id (from `BTRFS_IOC_FS_INFO`) waits for the natural commit without forcing one. Tested in the test VM; no privilege needed. Documented only as bare `#define`s in the uapi header. Transaction id 0 doesn't work: it returns at once. | btrfs only |
| Page writeback | `writeback:writeback_written` is a tracepoint and isn't an I/O completion. | no |

No documented interface gives a daemon a commit or writeback signal on ext4
or xfs. By your rule for kernel facts, a timer at the documented writeback
age is the design that needs no undocumented signal.

## What the model counts

TLC counts over a bounded scenario: one change (a create, or a chmod), at
most one sync point, the interval passing once, one read the cache
answers, jbd2's own commits, and the disk's idle timeout. The model has no
clock, only steps in any order the design and the load allow. "Ordered"
means the disk idles only when no timer is armed, so its idle timeout is
longer than both intervals. That is the case with real 10-20 minute
spin-down thresholds. "Free" means it may idle between any two steps.

| Design | Load | Spin-ups ordered / free | Commit writes by dcfs | Empty flushes | Violates |
|---|---|---|---|---|---|
| request (today) | light | **1** / 2-3 | 1 | 1 | NoIdleDirty NotSooner |
| request (today) | heavy | 0 / 1 | 1 | 0 | NoIdleDirty NotSooner |
| timer | light | 0 / 2-3 | 1 | 1 | NotSooner |
| timer | heavy | 0 / 1 | 1 | 0 | NotSooner |
| aligned (wake just after jbd2's commit) | light | 0 / 2-3 | 0-1 | 1 | none |
| aligned | heavy | 0 / 1 | 1 | 0 | NotSooner |
| event (wake on the commit event) | both | same as aligned | | | as aligned |

- **Every self-wake design removes today's spin-up** under "ordered", and
  never lets the disk idle with a dirty row.
- **The timer races jbd2 in the model.** The model has no clock, so the
  timer may fire before jbd2's 5 s commit, and its fsync then makes that
  commit itself (`NotSooner`). With the interval set to the writeback age
  (35 s or more against a 5 s commit), that ordering needs the commit to be
  late. So under light load the real timer should behave like "aligned".
  The model can't show this; the longer measurement run can.
- **Heavy load is your caution.** When the kernel's writeback is delayed,
  every design, aligned and event included, forces the commit sooner than
  the kernel would have. The disk is busy then, so it costs no spin-up, but
  it is an earlier commit, against `dirty-row-no-sooner` (F1062).
- **Crash safety holds for all four designs** under both loads:
  7,753-11,421 distinct states, every `MCidleAbort` property. "A cleared
  row is durable" holds in all 32 runs. Two deliberately broken designs
  fail as they should: one that clears rows after the probe alone (3
  states), and one that trusts the commit event and sends no fsync (10
  states). So a commit event could only ever choose *when* to sync. The
  fsync is still required.

## What it costs

### I/O per sync point

The timer does the same sync point today's design does. It changes when
that runs, not what it does. Per sync point after a change, on ext4:

- the probe's transaction commit: `W=1/8 F=1 U=1`, one 4 KiB commit block
  with a flush and FUA (measured, `ProbeIoFactsTest`, 6.18.65);
- an fsync of an object whose change the kernel has already committed: an
  empty flush, `W=1/0 F=1` each (measured). The same holds on xfs. btrfs
  does no I/O for it.

The F1287(b) 80 s windows (unverified) agree in size. A sync after the
kernel's commit adds about one flush, plus the commit-block write where the
probe runs, against doing nothing. An idle ext4 disk gets one empty flush
from a final syncfs; xfs and btrfs get nothing.

### Spin-ups

- **Today:** one per "change, quiet longer than the disk's idle timeout,
  then any request" episode.
- **Timer:** none, as long as the disk's idle timeout is longer than the
  writeback age (about 40 s). With 10-20 minute spin-down thresholds that
  holds with a wide margin.
- **Where it could cost one:** a disk set to spin down in under about 40 s
  ("free" in the model). The kernel's writeback, dcfs's flush and the
  probe's later commit can then each find the disk idle. Today's design has
  the same exposure there, and more.
- **Measured at 10 and 20 minutes** (25-minute idle tail after each
  workload, fsync only, one run per cell; the harness's final syncfs left
  out because no arm sends it): **timer, aligned and none: 0 spin-ups** on
  ext4, xfs and btrfs. **Request (today's trigger): 1 spin-up** on ext4
  (all three workloads) and on xfs (A and B at both thresholds, C at 10
  minutes), because its sync point waits for the next request and lands on
  a sleeping disk; 0 on btrfs, where the sync point found nothing left to
  write. **Being checked:** at the 30-second threshold, the timer arm shows
  one extra spin-up in workload B (1000 creates) on ext4 and btrfs. The
  test fired the timer at a flat 30 s rather than the chosen writeback age
  plus margin, and Gray is confirming what that wake was.

### Other costs

- **A larger dirty set:** about 40 s of changes instead of about 5 s,
  before a crash would need them re-read. Today's real bound is "until the
  next request", which is unbounded, so in practice this is tighter.
- **One daemon wake-up per dirty episode.** No wake-ups while clean.
- **A timer in the daemon.** `tools/banned_symbols.txt` bans
  `timerfd_create`, `timer_create`, `alarm` and `setitimer` ("no timers:
  wait on the event"). There is no documented event to wait on here, so
  this needs your allow line.

## Kernel facts it relies on

Your rule for kernel facts (F1290): rely on one only when no documented API
exists, no redesign avoids it without giving up another requirement such as
adding no I/O, and kernel-facts tests guard it.

| Assumption | Documented? | Status |
|---|---|---|
| The kernel writes back by itself within the commit interval and the dirty expiry, and these can be read. | yes `vm.rst`, `ext4.rst` `commit=`, btrfs `commit=`, `xfs.rst` `xfssyncd_centisecs` | Used for the interval only. If it's wrong, the cost is an earlier commit, never correctness. |
| fsync of a file makes its data and metadata durable; fsync of a directory makes its entries durable. | yes `fsync(2)` | The design fsyncs every dirty object, file and directory. |
| A directory fsync on ext4 also makes the created file's inode durable (one journal transaction). | no | **Not relied on**, since every object is fsynced. The price is one empty flush per extra file on ext4 and xfs. See decision 4. |
| The idle-abort probe: a same-value `trusted.*` xattr set reports an aborted journal on ext4. | no | From 24.8. No documented alternative and no redesign without added I/O. Guarded by `ProbeIoFactsTest`. |
| A commit event (tracepoint) means the change is durable. | no | Not used. The model shows trusting it is unsafe. |
| `CLOCK_MONOTONIC` doesn't count suspend. | yes `clock_gettime(2)` | Affects only how well the timer lines up with writeback, not correctness. |

## Benefits and drawbacks

**Benefits**

- No spin-up from a cache-only request, ever.
- The dirty set is bounded by time, not by the next request.
- A request never runs a backing syscall it doesn't need.
- Only documented interfaces for scheduling.
- Crash safety unchanged (model).

**Drawbacks**

- A daemon timer: an exception to the no-timers rule.
- Under heavy load it commits sooner than the kernel would. So does every
  other design.
- Its line-up with the kernel's writeback is inferred from the settings,
  not observed.
- A disk that spins down in under about 40 s can still be woken.

## Decisions for you

**Decided, russ, 2026-12-02:** "For 'Sync on a Timer' I accept all
recommendations in the document, and will allow this one timer to exist in
dcfs." So: the timer; a `timerfd_create` allow line for this one timer; the
interval derived from the backing's settings with `--sync_interval_sec`
removed; fsync every dirty object; accept the earlier commit under heavy
load.

**Added, russ, 2026-12-02:** when the timer fires, if the dirty set is
already empty (a caller's fsync or another sync point made every row
durable), it returns with no fsync, no ext4 probe and no I/O. On ext4 a
caller's fsync clears rows only after running the probe itself, while the
disk is busy anyway. If the set fills again before the timer fires, the
deadline restarts from the new first change. Being added to the model
before it is built.

### 1. Timer, or aligned/event?

**Recommended: the timer.** Aligned and event fare better only in the
model's best case, and they need a signal that ext4 and xfs don't document.
The btrfs `WAIT_SYNC` path could later refine btrfs alone.

### 2. Allow line for a timer

Allow `timerfd_create`, with `CLOCK_MONOTONIC` and a one-shot timer, armed
only while something is dirty.

### 3. The interval

**Recommended:** derive it at start from the backing's documented settings
plus a margin, and remove `--sync_interval_sec`.

### 4. ext4 directory fsync

**Recommended:** fsync every dirty object, which is documented and costs
one empty flush per extra file on ext4 and xfs, while the disk is spinning
anyway. The alternative relies on ext4's directory fsync covering the
file, which is undocumented and needs a kernel-facts test. It saves those
flushes.

### 5. Heavy load

Accept the earlier commit (no spin-up, the disk is busy). Or, when the
timer fires while the kernel still has writeback in flight
(`Dirty`/`Writeback` in `/proc/meminfo`, documented), re-arm once before
syncing. **Recommended:** accept it for now, and add the re-arm only if the
measurement shows it matters.

## Still open

- Review of the long-tail run (Hamming), and the explanation of the timer's
  extra 30-second spin-up in workload B.
- The model counts are from before 25.28g. Gray reruns them after 25.28g's
  model lands; the worker expects no change, since neither an open nor a
  fill is in these scenarios.
- Hamming's reviews of F1287(a) and (c).
- 24.8's adoption (fsync_known plus the sticky split) is still waiting for
  you. This proposal assumes it.
