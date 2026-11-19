# Disk-count variance: mixed ACE on ext4

Researched by: openai/gpt-6.1-sol (GPT-6.1 Sol)
Fact-checked by: yubaba/qwen3.8-27b (Qwen3.8-27B, another family; every
kernel and repository citation at Linux v6.18, 2026-11-11), after
nvidia/z-ai/glm-5.3-flash on 12fd4f10b, which agreed.

Status: investigation, not a fix or permission to unblock.
No production code, test pin, budget or tolerance is changed by this note.

## Question and result

The case is `//test/qemu:fault_ace_mixed_test_ext4`, plain build. The checked-in
read-byte ceiling is 18014208, with earlier observations 17989632..18001920;
the read-request ceiling is 752. Source:
`test/qemu/guest/io_budgets.txt:fault_ace_mixed_test_ext4`.
The supplied incident reports 18030592 bytes and 756 requests on 2026-11-11.
UNVERIFIED here: the incident's original presubmit capture was not supplied or
read in this lane; these incident values come from the job brief.

The base runs sit at 751 reads, above the recorded observation range of
746..749 in `io_budgets.txt`, and at 18001920
bytes, the top of its recorded byte range. The unmodified lane runs below
measure that baseline; they do not show a new regression against main.
Source: `test/qemu/guest/io_budgets.txt:fault_ace_mixed_test_ext4` and the
[captured runs](#captured-runs).

COMPUTED: 26.17c's request headroom is 752 + ceil(752 * 2 / 100) = 768.
The incident's 756 requests fit that headroom; only its exact read-byte
budget failed among these two counters. Byte counts receive no headroom:
`test/qemu/guest/strace_lib.sh:strace_budget_compare` and
`test/qemu/guest/strace_lib.sh:COST_DISK_COUNT_HEADROOM_KINDS`.

COMPUTED: incident minus ceiling = 18030592 - 18014208 = 16384 bytes.
COMPUTED: 16384 / 4096 = four pages above the ceiling.
COMPUTED: 18030592 - 18001920 = 28672 bytes above this lane's baseline.
COMPUTED: 28672 / 4096 = seven pages above this lane's baseline.

**The four pages above the ceiling are not yet attributed to specific file
offsets.** This lane did not reproduce the incident. The new captures show that
cache-filesystem synchronization before the existing cache drops changes dcfs's
read bytes. Earlier runs whose logs were not captured showed two single-page
reads of spread on the cache disk; the new pair does not reproduce that spread.
This is not a finding that
the original incident is necessarily WAL readahead. See the runs and the next
discriminating run below.

The intent remains exact, load-independent verdicts, not a larger sample or
more headroom. The authoritative step text is
[26.41, Count something deterministic](../phases/26-bumpers.md#2641-performance-bumpers-that-do-not-move-with-load-russ-2026-10-17).
The current headroom is in
`test/qemu/guest/strace_lib.sh:COST_DISK_COUNT_HEADROOM_KINDS` and
`test/qemu/guest/strace_lib.sh:COST_DISK_COUNT_HEADROOM_PCT`.

## What the meter actually observes

`test/qemu/cost_report.cc:Run` synchronizes, selects physical/loop disks (not
their device-mapper aliases), and sums the selected cgroup device counters via
`test/qemu/cost_report.cc:Counters`. The shell counterpart is
`test/qemu/guest/cost_lib.sh:cost_cgroup_io`. The meter records neither paths
nor offsets nor syscall return bytes. In the kernel,
`block/blk-cgroup.c:2201-2214`
(Linux v6.18, `blk_cgroup_bio_start`) adds the bio size to bytes and increments
the operation count. `block/blk-cgroup.c:1178-1208` (Linux v6.18,
`blkcg_print_one_stat`) prints the accumulated read bytes and operations.
Thus a page already in cache can satisfy a read without increasing this meter;
filesystem reads and readahead can increase it without an equivalent read
syscall byte count. The background-journal explanation is not established by
the aggregate COST line alone.

The guest booted Alpine kernel **6.18.60-0-virt**. Kernel source was read from
the local Linux repository's **v6.18** tag, not its checked-out v7.3-rc7 and not
an unavailable v6.18.60 tag. These citations establish the series-base paths;
equivalence to Alpine's patch release remains UNVERIFIED. The series pin and
floating patch policy are documented in
`third_party/linux/README.md:series-not-version`.

## Runs and instrumentation

The new captures ran on the pre-investigation main base, commit
`33ac1437c`, detached in this lane, then returned to the step branch. The
branch's two existing commits change only documentation. Every run used
the gate's `bazel test` with `--config=fast`, `--test_size_filters=`,
`--test_output=all`, `--cache_test_results=no`, and the literal target
`//test/qemu:fault_ace_mixed_test_ext4`. The empty size filter overrides
`.bazelrc`'s small-only fast filter; the initial invocation without that
override selected no tests and is not counted. No coverage or sanitizer was
used. Each invocation ran once, not from cache.

A lane-local, uncommitted wrapper ran one command with stdout/stderr redirected
to `.review/`, recording its command, cwd, exit status and capture-time
`date --iso-8601=seconds` before assembling the header and unchanged output.
These new capture files, not the old headerless logs, are committed.

Temporary reporting printed the cgroup `io.stat` after the existing
`test/qemu/guest/cost_lib.sh:cost_report`. Thus the baseline workload and its
cache-drop behavior remained plain, but reporting was instrumented: upstream
does not print per-disk lines itself. The cache-sync diagnostic additionally
printed snapshots before each sequence, after each event, and after the final
oracle and daemon kill in `test/qemu/guest/fault_ace.sh:mixed_run`, and added
`testutil syncfs /cache` immediately before each drop in `mixed_drop`.
All these edits were removed after the captures; no runner edit was needed.

These are measurement summaries, not verbatim command output:

| Experiment | Runs | dcfs read bytes | dcfs reads | Outcome | Capture |
|---|---:|---:|---:|---|---|
| Earlier unmodified first run, UNVERIFIED | 1 | 18001920 | 751 | pass observed | no |
| Earlier unmodified repetitions, UNVERIFIED | 3 | 18001920 each | 751 each | pass observed | no |
| Earlier instrumented baseline, UNVERIFIED | 3 | 18001920 each | 751 each | pass observed | no |
| Earlier readahead off, UNVERIFIED | 3 | 18001920 each | 751 each | pass observed | no |
| Earlier cache sync, UNVERIFIED | 3 | 19005440 / 18997248 / 19005440 | 801 / 799 / 801 | bodies pass; budgets fail observed | no |
| Earlier restored, UNVERIFIED | 1 | 18001920 | 751 | pass observed | no |
| New plain workload, reporting only | 2 | 18001920 each | 751 each | pass | plain-1 / plain-2 below |
| New cache sync, instrumented | 2 | 18997248 each | 799 each | bodies pass; budgets fail | cache-sync-1 / cache-sync-2 below |

COMPUTED: earlier runs total 1 + 3 + 3 + 3 + 3 + 1 = 14; new runs total
2 + 2 = 4. The earlier measurements were observed in runs whose logs were
not captured; none is upgraded to captured evidence by the new repetitions.

### Captured runs

The excerpts include final per-disk splits, so agreement of backing reads is
visible rather than inferred from the aggregate. Full captures retain Bazel's
per-target verdicts. Serial CRLF bytes are retained in the excerpts.

Plain workload, first run:

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/plain-1.log
COST cpu_us=4788792 reads=5431 writes=4495 sectors_read=72552 sectors_written=59312 flushes=1370 dcfs_reads=751 dcfs_writes=638 dcfs_read_bytes=18001920 dcfs_write_bytes=15736832
INVESTIGATION final io.stat
7:0 rbytes=978944 wbytes=0 rios=239 wios=4 dbytes=0 dios=0
7:1 rbytes=17022976 wbytes=15736832 rios=512 wios=634 dbytes=0 dios=0
```

Plain workload, second run:

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/plain-2.log
COST cpu_us=4751869 reads=5425 writes=4481 sectors_read=72504 sectors_written=59368 flushes=1353 dcfs_reads=751 dcfs_writes=636 dcfs_read_bytes=18001920 dcfs_write_bytes=15736832
INVESTIGATION final io.stat
7:0 rbytes=978944 wbytes=0 rios=239 wios=5 dbytes=0 dios=0
7:1 rbytes=17022976 wbytes=15736832 rios=512 wios=631 dbytes=0 dios=0
```

Cache-sync diagnostic, first run:

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/cache-sync-1.log
COST cpu_us=5060354 reads=5540 writes=5486 sectors_read=74984 sectors_written=68392 flushes=1574 dcfs_reads=799 dcfs_writes=947 dcfs_read_bytes=18997248 dcfs_write_bytes=17776640
INVESTIGATION final io.stat
7:0 rbytes=978944 wbytes=0 rios=239 wios=1 dbytes=0 dios=0
7:1 rbytes=18018304 wbytes=17776640 rios=560 wios=946 dbytes=0 dios=0
```

Cache-sync diagnostic, second run:

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/cache-sync-2.log
COST cpu_us=5051379 reads=5540 writes=5503 sectors_read=74984 sectors_written=68392 flushes=1591 dcfs_reads=799 dcfs_writes=950 dcfs_read_bytes=18997248 dcfs_write_bytes=17776640
INVESTIGATION final io.stat
7:0 rbytes=978944 wbytes=0 rios=239 wios=4 dbytes=0 dios=0
7:1 rbytes=18018304 wbytes=17776640 rios=560 wios=946 dbytes=0 dios=0
```

### Readahead off did not change dcfs's count

Earlier uncaptured diagnostic: one change relative to the instrumented
baseline was made after `fd_setup`, before
remounting, write zero to `queue/read_ahead_kb` for loop and dm devices. The
used loop and dm devices reported 2560 beforehand. This happened before new
daemon file opens. In the series-base kernel, `mm/readahead.c:141-146`
(Linux v6.18, `file_ra_state_init`) initializes per-file readahead from the
backing-device setting; `mm/readahead.c:554-580` (Linux v6.18,
`page_cache_sync_ra`) uses a requested-page-only path with readahead disabled.
This setting does not establish the absence of every filesystem metadata
prefetch path.

UNVERIFIED: earlier runs whose logs were not captured ended with cache disk
7:1 at 17022976
read bytes / 512 reads and backing disk `7:0` at 978944 bytes / 239 reads.
All three earlier zero-readahead runs ended with exactly the same values.
Whole-disk sectors read nevertheless changed from 72440..72480 in the
instrumented baseline to 71832..71880 with readahead disabled. Therefore
disabling this readahead setting alone is not a demonstrated fix for the
incident's dcfs count. Disk assignment comes from
`test/qemu/BUILD.bazel:fault_ace_mixed_test` and the runner's serial boot lines:
vdb is loop0/backing; vdc is loop1/cache. The dm counters duplicate their
underlying loop reads and must not be summed again. The new baseline final
splits are independently captured in [Captured runs](#captured-runs).

### Cache-drop eligibility: demonstrated dependency, not a safe pin

Restore default readahead; change only
`test/qemu/guest/fault_ace.sh:mixed_drop` to run
`testutil syncfs /cache` immediately before writing to `drop_caches`.
Both new test bodies passed their mixed fixtures, mixed sequences and
no-reclaim checks, but their disk budgets failed. The full captures above
preserve those verdicts. No ceiling was changed.
This diagnostic was removed, not proposed as a fix.

The new backing disk stayed at 978944 bytes / 239 reads; the cache disk ended
at 18018304 bytes / 560 reads in both runs. Backing reads still agree at the
end, with both final device splits shown in the cache-sync blocks in
[Captured runs](#captured-runs).

UNVERIFIED: in earlier runs whose logs were not captured, the cache disk
ended at 18026496 / 562, 18018304 / 560, and 18026496 / 562
(bytes / requests). The first differing boundary was observed after the
crash event in the create-handle-lookup-crash sequence: cache totals
4214784 / 137 versus 4210688 / 136. A second difference was observed after
crash3 in the unlink-listing-crash3-listing sequence: 10543104 / 329 versus
10534912 / 327. Those old boundaries are not quoted evidence and were not
reproduced by the new pair.

COMPUTED: earlier observed spread was 19005440 - 18997248 = 8192 =
2 * 4096 bytes and 801 - 799 = two requests; these inputs remain uncaptured.
The new pair has no read-count spread.

The new baseline-versus-sync final splits locate additional reads on the
cache filesystem ([Captured runs](#captured-runs)), but
do not distinguish database pages, WAL pages, WAL-index pages, or filesystem
metadata. Nor does it prove that the original presubmit had the same cause.
The sync experiment also changes cache durability, not just residency, so its
additional reads cannot all be assigned to eviction alone.

The source explains why a plain cache drop is not a fixed cold state:
`test/qemu/guest/fault_ace.sh:mixed_drop` deliberately omits synchronization.
`fs/drop_caches.c:19-49` (Linux v6.18, `drop_pagecache_sb`) calls
`invalidate_mapping_pages`; `mm/truncate.c:586-602` (Linux v6.18,
`invalidate_mapping_pages`) explicitly removes only clean, unmapped, unlocked
pages and does not block on I/O. `mm/truncate.c:325-339` (Linux v6.18,
`mapping_evict_folio`) refuses dirty or writeback folios and elevated
references.
Whether writeback has cleaned a page when the test drops caches therefore
changes eligibility. Which of those conditions caused each observed extra
read remains UNVERIFIED without per-page tracing.

`test/qemu/guest/fault_dcfs_lib.sh:fd_mount_backing` lengthens only the backing
filesystem's commit interval; the cache mount in
`test/qemu/guest/fault_dcfs_lib.sh:fd_restore` uses defaults. A global sync
before the drop is not a valid fix: it makes backing changes durable that the
crash sequence is testing for loss. A cache-only sync is also not a neutral
pin: the diagnostic above changed cache durability, and the earlier uncaptured
runs showed a moving count. The new matching pair does not prove a fixed
count. Retaining dirty pages is part of the test state, not noise to ignore.

## Proposed pins and next discriminating run

1. **Implement the already-decided syscall meter, not new tolerance.**
   [26.41 (6)](../phases/26-bumpers.md#2641-performance-bumpers-that-do-not-move-with-load-russ-2026-10-17)
   already requires replacing disk budgets with syscall-layer counts and then
   removing interim headroom. For that implementation, count read/write syscall
   attempts and returned bytes, separately for backing files, database, WAL,
   and WAL index; keep block I/O as diagnostic context. Trace all daemon
   threads and restarts, maintain descriptor identity through open/close/dup,
   and distinguish failed/short calls. `dcfs/backing.cc:ReadFile` uses `Pread`,
   whereas SQLite I/O needs coverage outside that backing wrapper:
   `dcfs/sqlite.cc:ApplyOpenPragmas` puts the database in WAL mode. Existing
   `test/qemu/guest/strace_lib.sh` is the first implementation path to examine,
   rather than adding a production counter. Syscall counts eliminate physical
   page residency/readahead as direct inputs; they do NOT by themselves prove
   deterministic SQLite work under concurrent requests or recovery states.
2. **Extend existing write attribution to reads; do not build a parallel
   attribution system.** `test/qemu/cost_report.cc:Run` already invokes
   `/bin/cost_attribution` when installed, reads its ledger, and reconciles
   attributed writes against the cgroup write bytes. The build's
   `cost_bpf_bio_queue` and `cost_bpf_file_open` artifacts come from
   `test/qemu/cost_bpf.c:on_bio_queue` and
   `test/qemu/cost_bpf.c:on_file_open`. The former currently attributes
   writes by ext4 write-completion identity and reads by the bio's
   page-cache mapping to its inode (the Per-file read attribution section
   below records that read path); the latter classifies WAL-index files.
   `test/qemu/cost_attribution.h:Attribution` already carries raw bytes,
   excluded bytes and a device/inode/generation ledger, keeping shared
   metadata in the raw total. Extend this machinery
   with read operation identity and read-side file/page ownership, preserving
   reconciliation and explicit unmatched metadata rather than applying the
   write-only ext4 ownership assumption to reads. Verify guest patch-level
   kernel source before choosing the read probes.

   Next run: unmodified workload plus that extension, not another aggregate
   sample. Keep the per-event device snapshots. Capture read/pread/readv
   entry/exit with fd-to-file identity, offsets and lengths, and kernel
   page-cache insertion/eviction plus block submission identity. Reconcile
   every selected-device cgroup read byte, including metadata and readahead;
   report unmatched bytes rather than dropping them. Record database, WAL
   and WAL-index inode identities at every restart because the test rebuilds
    the database. Check the two earlier, uncaptured boundaries above, then
    repeat on the original no-sync workload. A change only in block reads
    with identical syscall reads identifies cache/kernel work; changed
    WAL/database syscall reads require tracing SQLite recovery/checkpoint work.
    Verify the actual guest patch-level kernel source before selecting probes.
3. **Ordering pin, only if attribution calls for it.** The script already
   fixes its sequence list (`test/qemu/BUILD.bazel:fault_ace_mixed_test`) and
   uses filesystem freezes to place crash points
   (`test/qemu/guest/fault_ace.sh:mixed_event_crash3`). Check whether the
   divergence is page cleaning at `mixed_drop`, a different recovery state,
   or concurrent read ordering. Pin the responsible event with a state-based
   barrier and a red-then-green test; do not insert sleeps or extend commit
   intervals. No such barrier is proven here. A syscall ledger that still
   moves blocks replacement, rather than earning new tolerance.

No evidence here assigns the original four over-budget pages to a dcfs timer,
background thread, or concurrent request. Those remain UNVERIFIED hypotheses,
not exclusions. The existing crash tests and original ceilings must stay
intact; removing interim headroom awaits a demonstrated deterministic meter.

## Per-file read attribution (report-only slice)

The existing collector now follows a read bio's page-cache mapping to its
inode, rather than reusing the write-only completion identity. This matters
for this test: device-mapper replaces completion callbacks, and the filesystem
identities name DM devices while the charged devices are the underlying loop
disks. `test/qemu/cost_bpf.c:on_bio_queue` still selects only the test cgroup
and disks. Metadata, non-file mappings and ownership the probe cannot resolve
remain explicitly unattributed. Readahead with a file mapping is attributed
to that file. The ledger retains device/inode/generation identities across
database rebuilds; diagnostic basenames are escaped and capped at 127 bytes.

Source checked before choosing this read path: upstream stable Linux
v6.18.60, `fs/ext4/readpage.c:351-371` (`ext4_mpage_readpages`),
`drivers/md/dm.c:1405-1413` (`__map_bio`), and
`include/linux/page-flags.h:282-288,717-720` (`_compound_head`,
`FOLIO_MAPPING_FLAGS`). Runtime offsets come from the guest's BTF, not those
source layouts. Both captures identify the guest as 6.18.60-0-virt; Alpine's
additional patch set was not independently compared with upstream stable.

The two round-2 plain-build runs on `58af29a9b` used the unchanged workload,
without cache-only
synchronization, coverage, sanitizers, or `--config=fast`. Reporting is the
only instrumentation. Both ran uncached and passed. Their capture-time
headers record command, cwd, exit and date:

- [Round-2 attribution run 1](disk-count-variance-2026-11-11/captures/attribution-r2-1.log)
- [Round-2 attribution run 2](disk-count-variance-2026-11-11/captures/attribution-r2-2.log)

These supersede the pre-round-1 attribution captures linked in the history.
Round 1 changed unnamed regular-file reads from unattributed to per-identity
`<unknown>` rows (`test/qemu/cost_attribution_main.cc:Finish`). Neither new
run emitted such a row; the table explicitly shows their zero aggregate,
not an assumption that unknown identities are unattributable.

COMPUTED from each capture's `COST-FILE-READ` records, grouping successive
inode generations by basename (the full per-inode ledger is in each capture):

| File/category | Run 1 read bytes | Run 1 bios | Run 2 read bytes | Run 2 bios |
|---|---:|---:|---:|---:|
| Backing regular files, mapped | 0 | 0 | 0 | 0 |
| Unnamed regular files (`<unknown>`), mapped | 0 | 0 | 0 | 0 |
| Cache database (`dcfs.db`) | 159744 | 39 | 159744 | 39 |
| WAL (`dcfs.db-wal`) | 16687104 | 431 | 16687104 | 431 |
| WAL index (`dcfs.db-shm`) | 69632 | 17 | 69632 | 17 |
| Unattributed, including metadata | 1077248 | 263 | 1077248 | 263 |
| Total | 17993728 | 750 | 17993728 | 750 |

In these two runs, no read was mapped to a regular backing file, named or
unnamed; this does not exclude backing filesystem metadata reads. The
unattributed row is the residual after all inode rows, including any unknown
basenames, not a bucket for unnamed regular files.
COMPUTED: 159744 + 16687104 + 69632 + 1077248 = 17993728 and
39 + 431 + 17 + 263 = 750. Both equal the raw BPF header and the independently
printed cgroup read counters, as well as the existing COST read fields.

**No file is demonstrated to hold the earlier variable bytes.** These runs
are 8192 bytes / one bio below the earlier plain baseline, with that
difference in the WAL aggregate relative to the pre-round-1 captures. They
reproduce neither the incident nor the cache-sync spread. The WAL holds most
of the mapped bytes, but volume alone cannot
assign the earlier extra pages to it. Per-event tracing, syscall attribution,
and the discriminating cache-sync experiment remain outside this slice.

The attribution of that WAL difference, and which SQLite operation reads the
WAL, is in [Which SQLite operation reads the WAL, and what moved between
rounds](#which-sqlite-operation-reads-the-wal-and-what-moved-between-rounds).

`test/qemu/cost_report.cc:Run` leaves WAL-index subtraction disabled for this
report-only opt-in. The COST line's fields and formatting, all budgets,
headroom and verdict comparisons remain unchanged. Existing write-attributing
guests retain their prior exclusion path. The read unit cases failed first
on the missing API, then passed; the guest collection, report and initramfs
checks also passed. Round 1 additionally ran the new
`CostCollectionGuestTest.ReportsNamedAndUnnamedFileReads`, the reads-only
report path with `ReconcileWrites` still enabled, and
`//test/qemu:fault_ace_mixed_test_ext4`; its lane-local
`.review/round1-green.log` records passing collection, attribution, backing,
coverage-object and mixed-ext4 targets. That older log has no capture-time
header and is not promoted to committed quoted evidence. The round-2
mixed-ext4 captures above freshly exercise that reads-only reconciliation
path (`test/qemu/cost_report.cc:Run`). This does not complete the syscall
meter required by 26.41 (6), nor justify removing or increasing any budget.

### Name-map capacity check

`on_file_open` records all opened inode identities in the test cgroup,
without a device filter (`test/qemu/cost_bpf.c:on_file_open`). The name map
has 2048 entries by default (`test/qemu/cost_attribution_main.cc:Run`);
failed inserts still fail collection closed. Its entries are not deleted
during collection, so its final occupancy is also its peak occupancy.

The unchanged-tip plain-build `//dcfs:backing_test` passed uncached:
[capture](disk-count-variance-2026-11-11/captures/backing-r2.log).
A second uncached run passed all 64 cases and measured **357 names / 2048**:
[name-count capture](disk-count-variance-2026-11-11/captures/backing-names-r2.log).
COMPUTED: 2048 - 357 = 1691 unused entries in this run; this is not a
guarantee for other workloads or permission to raise the cap.

The second run temporarily counted keys in `maps[2]` with
`BPF_MAP_GET_NEXT_KEY` in `Finish`, after disabling the probes and before
writing the reports. It changed only reporting, not name collection or the
workload. The exact temporary patch is retained in the
[instrumentation capture](disk-count-variance-2026-11-11/captures/backing-names-instrumentation.log)
and was removed after measurement. No budget, headroom, cap, or collection
filter changed. The block-until-fixed decision remains in force.

## Which SQLite operation reads the WAL, and what moved between rounds

The "Per-file read attribution" section left open which SQLite operation
reads the WAL and what moved between the round-1 and round-2 captures. This
section answers both from the committed captures and the pinned SQLite
source, 3.53.4 (BCR `sqlite3`, pinned in `MODULE.bazel`), source file
`sqlite3.c`.

### The WAL is read by open-recovery and frame lookups, not a checkpoint

A checkpoint is the obvious candidate but does not run in this test. dcfs
checkpoints only on a clean shutdown: `dcfs/backing.cc:FinishRun` calls
`dcfs/sqlite.cc:Checkpoint`, which issues `SQLITE_CHECKPOINT_TRUNCATE`. The
test never takes that path: the daemon is always SIGKILLed
(`test/qemu/guest/fault_dcfs_lib.sh:fd_crash`) or power-cut, so there is no
clean close and no close-time checkpoint. `dcfs/sqlite.cc:ApplyOpenPragmas`
sets only `journal_mode=WAL`, `synchronous=NORMAL`, `foreign_keys=ON` and
`temp_store=MEMORY`; it never sets `wal_autocheckpoint`, so the
autocheckpoint threshold stays at SQLite's default of 1000 frames
(sqlite3.c:14858-14859). Every WAL generation in the captures holds far
fewer than 1000 frames, so no autocheckpoint fires and `walCheckpoint`
(sqlite3.c:69717) is never reached.

The WAL is in fact read by two operations, both on the reader side:

- **Open-recovery.** After every power cut or SIGKILL the daemon reopens the
  on-disk database with its WAL still present:
  `test/qemu/guest/fault_ace.sh:cut_and_restart` runs fd_cut, fd_crash,
  fd_restore, `fd_start` and then `drop_caches` (guest/lib.sh: syncs every
  filesystem, then drops the caches), and
  `test/qemu/guest/fault_ace.sh:mixed_restart_daemon` runs `fd_start` over
  the existing db and then `mixed_drop`. `mixed_drop` (a drop without the
  sync) is also run by `mixed_check` after a restart and starts the lookup
  and listing events. Only `test/qemu/guest/fault_ace.sh:begin` (through
  `test/qemu/guest/fault_ace.sh:ace_rebuild`, which removes `dcfs.db*`)
  starts from a fresh database with no WAL to recover. The on-disk `-shm`
  is stale after the kill (the daemon never ran a clean close), so SQLite
  must rebuild the wal-index from the WAL file: `walTryBeginRead`
  (sqlite3.c:70538) calls `walIndexReadHdr` (sqlite3.c:70178),
  `walIndexTryHdr` fails, and `walIndexRecover` (sqlite3.c:68908, called at
  sqlite3.c:70248) runs; the dropped caches make those recovery reads fresh
  block I/O. `walIndexRecover` reads
  the 32-byte WAL header (sqlite3.c:68953), sets
  `szFrame = szPage + WAL_FRAME_HDRSIZE` (sqlite3.c:68996) and the last
  frame (sqlite3.c:69007), then reads every frame: for frame i it reads
  `szFrame` bytes at offset `walFrameOffset(i, szPage)`
  (sqlite3.c:69021-69026). With `WAL_FRAME_HDRSIZE` 24 (sqlite3.c:67995),
  `WAL_HDRSIZE` 32 (sqlite3.c:67998) and a 4096-byte page, each recovery
  frame read is 4120 bytes at offset 32 + (i-1)*4120.

- **Reader frame lookups.** A reader that finds a page in the WAL reads it
  through `readDbPage` (sqlite3.c:62702), which calls
  `sqlite3WalFindFrame` (sqlite3.c:62713, a shm-only lookup with no WAL I/O)
  and then `sqlite3WalReadFrame` (sqlite3.c:62717, defined at
  sqlite3.c:71176). That reads 4096 bytes at offset
  `walFrameOffset(i, sz) + WAL_FRAME_HDRSIZE` = 56 + (i-1)*4120
  (sqlite3.c:71188-71190). Because `test/qemu/guest/fault_ace.sh:mixed_drop`
  (`echo 3 > /proc/sys/vm/drop_caches`) runs after a restart and starts the
  lookup and listing events, lookup WAL re-reads after a drop are fresh
  block I/O. A per-inode WAL row is
  therefore recovery reads plus post-drop lookup re-reads, not simply the WAL
  file size, so the aggregate cannot be decomposed into the two from the
  captures alone.

### The round-1-to-round-2 difference is one WAL read, not one generation

The brief's "one WAL generation fewer" is imprecise. Both rounds have
exactly 24 WAL inode generations, and the per-generation (bytes, bios)
multisets are identical except for one row, which shrank from 589824 bytes /
13 bios in round 1 to 581632 bytes / 12 bios in round 2:

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/attribution-1.log
COST-FILE-READ file=253:1/14/717765148/dcfs.db-wal bytes=589824 count=13
```

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/attribution-r2-1.log
COST-FILE-READ file=253:1/14/413416475/dcfs.db-wal bytes=581632 count=12
```

The same single row appears in the second capture of each round:

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/attribution-2.log
COST-FILE-READ file=253:1/14/3770085090/dcfs.db-wal bytes=589824 count=13
```

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/attribution-r2-2.log
COST-FILE-READ file=253:1/14/3596162475/dcfs.db-wal bytes=581632 count=12
```

COMPUTED: 589824 - 581632 = 8192 bytes and 13 - 12 = 1 bio; 8192 / 4096 =
2 pages, so the row shrank by two pages (589824 / 4096 = 144 pages to
581632 / 4096 = 142 pages).
COMPUTED: the WAL aggregate moved by the same one row, 16695296 - 16687104 =
8192 bytes and 432 - 431 = 1 bio.

The 8192-byte / 1-bio move matches the frame geometry above. A recovery
frame read is 4120 bytes at offset 32 + (i-1)*4120 and a lookup page read is
4096 bytes at offset 56 + (i-1)*4120; each crosses a 4096-byte page boundary,
so each page-rounds to two pages = 8192 bytes. The move is therefore exactly
one 4120-byte recovery frame read (page-rounded to two pages) or two 4096-byte
lookup page reads coalesced into one bio. The COST lines show the same read
move and a correlated write move:

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/attribution-1.log
COST cpu_us=5853307 reads=5420 writes=4491 sectors_read=72464 sectors_written=59408 flushes=1361 dcfs_reads=751 dcfs_writes=633 dcfs_read_bytes=18001920 dcfs_write_bytes=15736832
```

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/attribution-r2-1.log
COST cpu_us=4551223 reads=5428 writes=4457 sectors_read=72520 sectors_written=59288 flushes=1332 dcfs_reads=750 dcfs_writes=628 dcfs_read_bytes=17993728 dcfs_write_bytes=15704064
```

COMPUTED: the read fields moved 18001920 - 17993728 = 8192 bytes and
751 - 750 = 1 bio, the WAL row above; the write fields moved 15736832 -
15704064 = 32768 bytes (4 x 8192) and 633 - 628 = 5 bios (634 - 627 = 7 in the
second pair of captures), so the write byte count is stable within a round
while its bio count is not.

Best-effort attribution: one extra committed WAL frame in round 1, read back
during post-cut open-recovery. The alternative (two extra post-drop lookup
page reads) is not excluded by the aggregate data, because the bio layer can
coalesce adjacent page reads and the per-inode row sums both read types.

### Proposed pin

For 26.41 (6) "count something deterministic" -- replace the disk count
budgets with syscall-layer counts so a verdict never depends on page-cache,
readahead or journal-commit timing -- the discriminating meter here is a
syscall-layer count of WAL reads by (length, offset), not a disk-bio budget.
The two read types have distinct, stable signatures on the WAL file:

- recovery frame read: length 4120, offset 32 + (i-1)*4120;
- lookup page read: length 4096, offset 56 + (i-1)*4120.

They differ in both length (4120 vs 4096) and offset within the 4120-byte
frame stride (32 vs 56), so a (length, offset) meter separates them and
attributes any round-to-round move to a specific read type deterministically,
which is what removing 26.17c's +2% headroom requires. A lighter test-only
alternative is to have the WAL report its frame count (mxFrame) at the end of
`walIndexRecover`, so a recovery reads exactly that many 4120-byte frames and
the remainder of the WAL row is lookup. Either is reporting-only; neither
changes a budget, headroom, or the workload.

### Capture commits

The committed captures' headers record command, cwd, exit and date but not
the commit; the captures are byte-exact evidence and are not modified, so the
run commit of each is recorded here. The round-1 attribution captures ran on
the read-attribution implementation `f5ed78a13` and were recorded by
`8512c6dcc`, which added only the note and the two captures, no code. The
round-2 attribution captures ran on `58af29a9b` (a "fold round 1" commit
parallel to, not an ancestor of, the in-branch `08f873120`) and were recorded
by `76f1177f0`. The plain and cache-sync captures ran on `33ac1437c`. No
gitignored log is cited as evidence in this section; every quoted line is
from a committed capture under
`docs/plan/notes/disk-count-variance-2026-11-11/captures/`.

### The frame count is stable; the pre-start stat moves 65536 metadata bytes

The lost test-only diagnostic is re-added to
`test/qemu/guest/fault_dcfs_lib.sh:fd_start`; it prints the frame count of
the WAL the daemon is about to recover, one line per `fd_start` call that
finds a WAL to recover (each restart or cut in a mixed run), before the
daemon starts:

```sh
	# WALFRAMES: the WAL the daemon is about to recover, frame by frame (a
	# frame is 4120 bytes after the 32-byte header), for the mixed runs.
	# Gated on the kernel command-line word dcfs_walframes=1 (run-qemu.sh
	# turns DCFS_WALFRAMES=1 into it), off by default: the stat(2) below
	# warms the WAL's metadata pages in the page cache, and the bio meter
	# (test/qemu/cost_bpf.c:on_bio_queue) then no longer sees the daemon's
	# recovery-open metadata reads, so an un-gated print would lower
	# dcfs_read_bytes by 65536.
	case " $(cat /proc/cmdline) " in *" dcfs_walframes=1 "*)
		[ -n "${MIXED_SEQ:-}" ] && [ -f "$CACHE_DIR/dcfs.db-wal" ] && \
			wf_s=$(stat -c %s "$CACHE_DIR/dcfs.db-wal") && \
			echo "WALFRAMES frames=$(( (wf_s - 32) / 4120 )) size=$wf_s seq=$MIXED_SEQ"
		;; esac
```

Each of the eight with-diagnostic runs prints exactly 46 WALFRAMES lines:
4 in the fixture phase (the two negative-fixture runs, two lines each) and
42 in the mixed phase. All 46 lines are byte-identical across the eight
captures, every line satisfies size = 32 + frames x 4120 exactly, and the
frame counts span 60 to 145 over the 22 mixed sequences (24 distinct
sequences counting the two fixture ones). The longest consecutive run is
three lines:

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/walframes-5.log
WALFRAMES frames=72 size=296672 seq=unlink crash3 cutahead crash3
WALFRAMES frames=103 size=424392 seq=unlink crash3 cutahead crash3
WALFRAMES frames=131 size=539752 seq=unlink crash3 cutahead crash3
```

The pre-start stat also explains why dcfs_read_bytes dropped 65536 when
the diagnostic was added. The diagnostic's `[ -f ]` and `stat -c %s` read
the WAL's directory entry and inode before the daemon starts, warming
those metadata pages into the page cache; the daemon's recovery-open
metadata reads then hit the cache and are no longer charged to the dcfs
cgroup. The whole delta is in the unattributed (metadata) row. Without
the diagnostic:

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/nodiag-1.log
COST-FILE-READ file=unattributed bytes=1077248 count=263
```

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/nodiag-1.log
COST-READ-CGROUP bytes=18001920 count=751
```

With the diagnostic:

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/walframes-5.log
COST-FILE-READ file=unattributed bytes=1011712 count=247
```

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/walframes-5.log
COST-READ-CGROUP bytes=17936384 count=735
```

COMPUTED: 1077248 - 1011712 = 65536 bytes and 263 - 247 = 16 reads, and
16 x 4096 = 65536, so the delta is 16 metadata page reads; the cgroup
total moves the same: 18001920 - 17936384 = 65536 bytes and 751 - 735 =
16 reads.

All eight with-diagnostic runs are identical on the read side: per-file
read multisets db 159744/39, wal 16695296/432, shm 69632/17, unattributed
1011712/247, total 17936384/735. Both without-diagnostic runs are
identical to each other and differ from the with-diagnostic runs only in
the unattributed row. The write side moves:

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/walframes-5.log
COST cpu_us=5139876 reads=5421 writes=4477 sectors_read=72472 sectors_written=59344 flushes=1350 dcfs_reads=735 dcfs_writes=628 dcfs_read_bytes=17936384 dcfs_write_bytes=15708160
```

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/walframes-7.log
COST cpu_us=4944142 reads=5424 writes=4482 sectors_read=72496 sectors_written=59376 flushes=1354 dcfs_reads=735 dcfs_writes=634 dcfs_read_bytes=17936384 dcfs_write_bytes=15736832
```

COMPUTED: 15736832 - 15708160 = 28672 = 7 x 4096, so the write byte count
moves by whole pages; the write bio count spans 623 to 639 across the ten
runs. The bio layer coalesces adjacent page writes, which moves the bio count
but not the byte total; the byte move is the pages written back a different
number of times (writeback timing, an inference from the byte totals
alone; the loaded reproduction below does not support it). Neither is
workload-moved.

The proposed deciding count pins the read side exactly: dcfs_read_bytes =
17936384 with the diagnostic in place, the read-request count 735, the
per-file read multiset, and the 46 byte-identical WALFRAMES frame
counts. It does not pin dcfs_write_bytes or the write bio count
dcfs_writes, which move with coalescing. The pin sits below the read-byte
ceiling that `test/qemu/guest/io_budgets.txt:fault_ace_mixed_test_ext4`
records. This is a proposal only; it changes no budget, headroom or
workload, and it complements the Proposed pin above, whose syscall-layer
meter would attribute any future read move to a read type. Superseded
before it was adopted: the loaded runs below read the same total's
neighbours 17940480 and 17928192 with the diagnostic and workload
unchanged, so dcfs_read_bytes is not a pinnable count and the pin has to
sit on the rows the loaded runs left stable.

The run commit of each capture set: walframes-1 to walframes-4 ran in
lane-20 on 2612ef59b (dirty) with --test_output=all; walframes-5 to
walframes-8 and nodiag-1 to nodiag-2 ran in lane-25 on 2612ef59b with
--test_output=streamed, nodiag-1 on a clean tree and the rest dirty.
The walframes captures ran with the diagnostic on and the nodiag
captures with it off; it was un-gated in the trees they ran on, and it
is now gated on the kernel command-line word dcfs_walframes=1, which
run-qemu.sh appends when DCFS_WALFRAMES=1 is set
(`bazel test --test_env=DCFS_WALFRAMES=1`), and the budgeted run does
not set it. The deviation from --test_output=all is forced by the shared
disk cache (.bazelrc's --disk_cache=~/.cache/bazel-disk-cache), which
holds the test result: --test_output=all restores the cached result and
prints no test output, so only --test_output=streamed forces a live
re-execution.

### Under sustained host load the on-disk WAL size does not move

To test whether guest timer-driven writeback timing decides which WAL
frames reach the cache disk before the power cut, the mixed ext4 run was
reproduced under sustained host load. The gate caps `--local_test_jobs` to
2 (`tools/agents/bazel_gate.py:TEST_JOBS`, appended after the caller's
flags and only lowered), so `--local_test_jobs=8` ran the eight
invocations in four waves of two, not eight in parallel; the actual test
concurrency is 2. A background busy-loop held six of the host's eight
cores for the duration of each capture. Two loaded eights were captured:

- [Loaded eight 1](disk-count-variance-2026-11-11/captures/loaded-1.log)
- [Loaded eight 2](disk-count-variance-2026-11-11/captures/loaded-2.log)

**The on-disk WAL size (the frames) did not move.** All sixteen loaded
runs print exactly 46 WALFRAMES lines, byte-identical to the quiet
baseline (`walframes-1` to `walframes-8`) and to each other; the frame
counts still span 60 to 145 over the 22 mixed sequences. The on-disk WAL
size at the moment the daemon recovers is therefore load-invariant:

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/loaded-2.log
WALFRAMES frames=84 size=346112 seq=create handle cutahead lookup
```

**What moved in the per-file rows.** The database and WAL-index rows are
stable across all sixteen runs (db 159744/39, shm 69632/17). Two runs
moved, each in a different row:

- Loaded eight 1, run 1: the unattributed (metadata) row gained one
  4096-byte read, 1015808/248 against 1011712/247 in the other fifteen.
- Loaded eight 2, run 4: the WAL read row lost one 8192-byte bio,
  16687104/431 against 16695296/432 elsewhere, while its 46 WALFRAMES
  lines stayed identical to the quiet baseline.

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/loaded-1.log
COST-FILE-READ file=unattributed bytes=1015808 count=248
```

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/loaded-1.log
COST-READ-CGROUP bytes=17940480 count=736
```

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/loaded-2.log
COST-READ-CGROUP bytes=17928192 count=734
```

COMPUTED: 17940480 - 17936384 = 4096 bytes and 736 - 735 = 1 read, all in
the unattributed row (1015808 - 1011712 = 4096, 248 - 247 = 1). COMPUTED:
17936384 - 17928192 = 8192 bytes and 735 - 734 = 1 read, all in the WAL
row (16695296 - 16687104 = 8192, 432 - 431 = 1). Both are whole-page bio
moves; the WAL row move is one 8192-byte (two-page) bio of WAL reads that
the baseline issued and run 4 did not.

**Verdict on the writeback-timing hypothesis.** It is not supported by
this reproduction. The on-disk WAL size at cut (WALFRAMES) is identical
under load and quiet, so guest timer-driven writeback does not change
which frames reach the cache disk before the power cut. The moves that do
occur under load are in the read side below the VFS layer: one metadata
page in loaded eight 1 run 1, and one two-page WAL read bio in loaded
eight 2 run 4. That is readahead, page-cache residency and bio coalescing
below the VFS layer, not a change in the on-disk WAL. Across the study's
34 runs the bio read total is stable after the diagnostic's 65536-byte /
16-read effect: the 32 runs that ran with the diagnostic (the 8 walframes,
16 loaded and 8 vfs-meter runs) sit at 17936384/735 except the two loaded
deviants above, and the 2 runs that ran without it (nodiag-1 and nodiag-2)
sit at 18001920/751. COMPUTED: 18001920 - 17936384 = 65536 and 751 - 735 =
16, the diagnostic's span. A writeback pin (disabling
`vm.dirty_writeback_centisecs` and raising `vm.dirty_expire_centisecs`)
targets the on-disk WAL size, which already does not move, so it is not
the deciding change for the read side.

**Deciding change (no budget, headroom, or workload change).** Implement
the syscall-layer meter from the [Proposed pin](#proposed-pin) above (or
its lighter form, reporting the WAL's `mxFrame` at the end of
`walIndexRecover`). As built, the meter reports per-file VFS read totals
(bytes and count per file identity); the (length, offset) split the
Proposed pin sketched, which would separate the recovery frame reads (4120
at 32 + (i-1)*4120) from the lookup page reads (4096 at 56 + (i-1)*4120),
is not built and is open. The per-file totals count SQLite's WAL reads at
the syscall layer, where they are deterministic and immune to the
below-VFS readahead/coalescing variance the loaded reproduction exposed.
The disk-bio read rows (WAL and unattributed metadata) are load-sensitive
and should be reported as diagnostic context, not pinned; the
load-invariant signal to pin is the syscall-layer WAL read count, the
database and WAL-index rows, and the 46 byte-identical WALFRAMES frame
counts -- the syscall-layer per-file rows of dcfs's own files (database,
WAL, -shm, backing files; not `/dev/fuse` or procfs,
[as measured below][vfs-meter])
plus the database and -shm bio rows (db 159744/39, shm 69632/17 in all
sixteen runs), not the WAL bio row, which lost one 8192-byte bio in
loaded-2 run 4. The loaded subsection above is what showed the bio-layer
total is not pinnable: it reads the metadata-inclusive dcfs_read_bytes =
17936384 as 17940480 or 17928192, so the pin must sit on the
syscall-layer and file-attributed rows, not the bio-layer total.

[vfs-meter]: #the-vfs-write-keys-are-stable-the-read-keys-move-with-fuse-request-reads

**Capture commits.** loaded-1 ran on 3d775ce7b on a clean tree; loaded-2
ran on 3d775ce7b with the tree dirty only by the untracked loaded-1.log.
Both used this command through the gate, which caps the test concurrency
to 2:

    --config=fast --test_size_filters= --test_output=streamed
    --cache_test_results=no --runs_per_test=8 --local_test_jobs=8

### The VFS write keys are stable; the read keys move with FUSE request reads

To check whether the new VFS meter keys (26.41 (6)) are identical while the bio
counts move, the mixed ext4 run was captured eight times on the meter commit:

- [VFS meter eight](disk-count-variance-2026-11-11/captures/vfs-meter-1.log)

**The VFS write keys are identical in all eight.** dcfs_vfs_writes is 13998 and
dcfs_vfs_write_bytes is 15494477 in every run, and the per-file VFS write rows
(COST-FILE-VFS-WRITE) are the same multiset in every run.

**The VFS read keys move.** dcfs_vfs_reads spans 13184 to 13219 and
dcfs_vfs_read_bytes spans 22419591 to 22420634 over the eight runs.

**The mover is the daemon's /dev/fuse reads**, the daemon reading FUSE requests
from the kernel. Its per-file VFS read row spans count 6303 to 6338 and bytes
376706 to 377746:

```capture=docs/plan/notes/disk-count-variance-2026-11-11/captures/vfs-meter-1.log
COST-FILE-VFS-READ file=0:6/92/1305474936/fuse bytes=377570 count=6332
```

COMPUTED: dcfs_vfs_reads minus the /dev/fuse read count is exactly 6881 in
every one of the eight runs, and the non-fuse read bytes move by only 17 bytes
(22042873 to 22042890), against the /dev/fuse bytes' 1040-byte span
(COMPUTED: 377746 - 376706 = 1040; 1043 is the total dcfs_vfs_read_bytes'
span, 22420634 - 22419591).

COMPUTED from the capture's `COST-FILE-VFS-READ` rows, grouping the two
runs' inode numbers by basename (the full per-inode ledger is in the
capture): only /proc/stat and /proc/status moved between run 1 and run 5,
/proc/stat by 9 bytes (19117 to 19126) and /proc/status by 8 bytes (236223
to 236231); every other basename is byte- and count-identical, and the
per-basename read counts are constant (stat 142, status 556). COMPUTED:
9 + 8 = 17, the whole non-fuse move. That the move is procfs
content-length noise is an inference from the diff, not a measurement of
the mechanism. The entire read-key movement is therefore the FUSE
request-read count: the meter is consistent, and the non-determinism is in
the FUSE control-plane request stream, not in the meter.

**The bio read keys do not move; the bio write keys do.** The bio read totals
dcfs_reads (735) and dcfs_read_bytes (17936384) and the per-file bio read rows
(COST-FILE-READ) are identical in all eight, matching the quiet baseline. The
bio write totals move, as they do under load: dcfs_writes spans 623 to 636 and
dcfs_write_bytes is 15736832 in two runs and 15708160 in the other six.

So the question's premise is half-true: the new VFS write keys are identical in
all eight, but the new VFS read keys move (with the FUSE request reads), and the
bio read keys are stable while the bio write keys move. The VFS meter is
deterministic in the sense that it counts exactly what the syscalls returned;
the read-key movement is genuine FUSE control-plane traffic variance, not a
metering defect.

**Run commit.** vfs-meter-1 ran on dcc95f070, the VFS meter commit before a
format and citation amend to 0fb649719. It used this command through the
gate, which caps the test concurrency to 2:

    --config=fast --test_size_filters= --test_output=streamed
    --cache_test_results=no --runs_per_test=8 --local_test_jobs=8
