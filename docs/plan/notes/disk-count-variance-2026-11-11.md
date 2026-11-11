# Disk-count variance: mixed ACE on ext4

Researched by: openai/gpt-6.1-sol (GPT-6.1 Sol)
Fact-checked by: pending Gemini-family reviewer.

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

Main already sits at 751 reads, above the recorded observation range in
`io_budgets.txt`'s `dcfs_reads 752   # observed 746..749`, and at 18001920
bytes, the top of its recorded byte range. The unmodified lane runs below
measure that baseline; they do not show a new regression against main.
Source: `test/qemu/guest/io_budgets.txt:fault_ace_mixed_test_ext4` and the
[preserved evidence](disk-count-variance-2026-11-11-evidence.md#cost-lines).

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
offsets.** This lane did not reproduce the incident. It did demonstrate that
cache-filesystem synchronization before the existing cache drops changes dcfs's
read bytes, and that the modified workload itself differs by two single-page
reads between runs, entirely on the cache disk. This is not a finding that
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

All tests below ran through the gate and QEMU, with the literal target
`//test/qemu:fault_ace_mixed_test_ext4`, `--nocache_test_results`,
`--test_output=errors`, and shell redirection at test time to lane-local
logs. No coverage or sanitizer configuration was used. Repetitions
used `--runs_per_test=3`; these were executed runs, not cached results.

The common command prefix was
`python3 -I tools/agents/bazel_gate.py bazel test`, with
`--config=agent --nocache_test_results --test_output=errors`, after changing
to this lane. The [committed evidence](disk-count-variance-2026-11-11-evidence.md)
preserves the surviving COST lines and the differing device snapshots verbatim.
Successful errors-only Bazel output does not include COST: the first four
counts were read using the Read/Grep tools from their Bazel test logs before
later invocations replaced them. Their COST lines are now unavailable, so
those four measurements remain UNVERIFIED against a durable capture; they
are not reconstructed here. Instrumented runs additionally captured serial
output while the test ran. The restored run's test log still survives.

Temporary instrumentation, removed after the experiments:

- `test/qemu/guest/fault_ace.sh:mixed_run`: print the cgroup `io.stat` before
  each sequence, after each event, and after the final oracle and daemon kill.
- `test/qemu/scripts/run-qemu.sh`: its existing `LOG` assignment was optionally
  replaced by `$DCFS_INVESTIGATION_LOG_DIR/serial-$$.log`. The environment
  variable named a lane-local log directory. This only preserved the
  runner's existing serial capture outside Bazel's mutable testlog directory.
- Instrumented runs used `--test_strategy=standalone`. An initial attempt
  using `--test_strategy=local` did not run a test: Bazel reported that the
  available strategies were `exclusive` and `standalone`. That attempt ran
  no tests and is not counted below.

These are measurement summaries, not verbatim command output:

| Experiment | Runs | dcfs read bytes | dcfs reads | Outcome |
|---|---:|---:|---:|---|
| Unmodified baseline, first run (COST capture unavailable) | 1 | 18001920 | 751 | pass |
| Unmodified baseline, repetitions (COST captures unavailable) | 3 | 18001920 each | 751 each | pass |
| Instrumented baseline | 3 | 18001920 each | 751 each | pass |
| Readahead off, instrumented | 3 | 18001920 each | 751 each | pass |
| Cache sync, instrumented | 3 | 19005440 / 18997248 / 19005440 | 801 / 799 / 801 | bodies pass; budgets fail |
| Restored (all diagnostic edits removed) | 1 | 18001920 | 751 | pass |

The order of the cache-sync row is serial captures `serial-9611.log`,
`serial-9613.log`, `serial-9804.log`, not Bazel run-number order.
Baseline serial captures are `serial-4561.log`, `serial-4564.log`,
`serial-4754.log`; zero-readahead captures are `serial-7118.log`,
`serial-7119.log`, `serial-7311.log`; their excerpts are committed beside this
note.

COMPUTED: the table totals 1 + 3 + 3 + 3 + 3 + 1 = 14 runs: five
unmodified, three instrumented baseline, three with readahead off, and three
with cache sync. Eleven omits the cache-sync runs; the retained evidence
supports all three instrumented groups, so they cannot be collapsed into one.

### Readahead off did not change dcfs's count

One change relative to the instrumented baseline: after `fd_setup`, before
remounting, write zero to `queue/read_ahead_kb` for loop and dm devices. The
used loop and dm devices reported 2560 beforehand. This happened before new
daemon file opens. In the series-base kernel, `mm/readahead.c:138-145`
(Linux v6.18, `file_ra_state_init`) initializes per-file readahead from the
backing-device setting; `mm/readahead.c:554-580` (Linux v6.18,
`page_cache_sync_ra`) uses a requested-page-only path with readahead disabled.
This setting does not establish the absence of every filesystem metadata
prefetch path.

All three baseline device captures ended with cache disk `7:1` at 17022976
read bytes / 512 reads and backing disk `7:0` at 978944 bytes / 239 reads.
All three zero-readahead captures ended with exactly the same values.
Whole-disk sectors read nevertheless changed from 72440..72480 in the
instrumented baseline to 71832..71880 with readahead disabled. Therefore
disabling this readahead setting alone is not a demonstrated fix for the
incident's dcfs count. Disk assignment comes from
`test/qemu/BUILD.bazel:fault_ace_mixed_test` and the runner's serial boot lines:
vdb is loop0/backing; vdc is loop1/cache. The dm counters duplicate their
underlying loop reads and must not be summed again.

### Cache-drop eligibility: demonstrated dependency, not a safe pin

Restore default readahead; change only
`test/qemu/guest/fault_ace.sh:mixed_drop` to run
`testutil syncfs /cache` immediately before writing to `drop_caches`.
All three test bodies still passed their mixed fixtures, mixed sequences and
no-reclaim checks, but their disk budgets failed. No ceiling was changed.
This diagnostic was removed, not proposed as a fix.

The backing disk stayed at 978944 bytes / 239 reads. The cache disk ended at
18026496 / 562, 18018304 / 560, and 18026496 / 562 (bytes / requests).
In the first two captures, the first differing boundary is
`create handle lookup crash / crash`: cache totals 4214784 / 137 versus
4210688 / 136. The second difference appears at
`unlink listing crash3 listing / crash3`: 10543104 / 329 versus
10534912 / 327. Backing reads still agree at the end.

COMPUTED: 19005440 - 18997248 = 8192 = 2 * 4096 bytes of spread.
COMPUTED: 801 - 799 = two requests of spread in the modified workload.

This locates a real page-sized read dependency on the cache filesystem, but
does not distinguish database pages, WAL pages, WAL-index pages, or filesystem
metadata. Nor does it prove that the original presubmit had the same cause.
The sync experiment also changes cache durability, not just residency, so its
additional reads cannot all be assigned to eviction alone.

The source explains why a plain cache drop is not a fixed cold state:
`test/qemu/guest/fault_ace.sh:mixed_drop` deliberately omits synchronization.
`fs/drop_caches.c:19-40` (Linux v6.18, `drop_pagecache_sb`) calls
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
pin: the diagnostic above changed cache durability and still had a moving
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
   `test/qemu/cost_bpf.c:on_file_open`. The former currently filters out reads
   and uses ext4 write-completion identity for per-inode attribution; the
   latter classifies WAL-index files. `test/qemu/cost_attribution.h:Attribution`
   already carries raw bytes, excluded bytes and a device/inode/generation
   ledger, keeping shared metadata in the raw total. Extend this machinery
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
   the database. Compare the two boundaries isolated above, then repeat on
   the original no-sync workload. A change only in block reads with identical
   syscall reads identifies cache/kernel work; changed WAL/database syscall
   reads require tracing SQLite recovery/checkpoint work. Verify the actual
   guest patch-level kernel source before selecting probe locations.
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
