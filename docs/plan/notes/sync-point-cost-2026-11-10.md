# Sync-point cost: ext4 and xfs measured; btrfs measured on Linux v6.18

Measured by: OpenAI GPT-6.1 Sol and Gemini 3.8 Flash (High), 2026-11-10.
Independent fact-check: not performed (this assignment prohibits delegation).

## Scope and evidence

`test/qemu/guest/sync_point_cost_test.cc:RunMatrix` implements the matrix in
[sync-point-counts](sync-point-counts-2026-11-07.md), section 4. Each cell
formats a fresh, unpartitioned 2 GiB virtio disk twice, with one guest vCPU
and 512 MiB RAM. P is 1,024 overwritten, previously allocated 4 KiB client
pages. C means creates only; U means creates plus one unlink and one rename
as specified in section 4.1. Both include the overwritten client data.

A calls fsync on each of N open directory descriptors. B calls syncfs,
fstatvfs and, only when `dcfs/kernel_release.h:SyncfsFailsOnStoppedSource`
returns false, fsync on the root. On the observed guest, 6.18.60-0-virt,
ext4 and xfs B ran **without** root fsync. Btrfs B ran **with** root fsync
(`SyncfsFailsOnStoppedSource` returns false for btrfs). The code
selects its root-fsync arm using that same production predicate, not a
benchmark-specific filesystem table.

Captures made through the Bazel gate, with `--test_output=errors` and stdout
and stderr redirected at invocation time. Key lines are quoted verbatim
below; "log line N" refers to the line number within that run's own log.

- Failing-first parser test:
  ```text
  //test/qemu:sync_point_counts_test                                       FAILED in 1.8s
  Executed 1 out of 1 test: 1 fails locally.
  ```
- Subsequent guest unit-test pass:
  ```text
  Executed 1 out of 1 test: 1 test passes.
  ```
- Regression tests caught a changed error-message separator during the style
  refactor; fixed without changing the tests' expected messages:
  ```text
  test/qemu/guest/sync_point_counts_test.cc:148: Failure
  Value of: ParseSyncTrace(trace, spec, "254:16", kPid)
  Expected: has a status code that is equal to FAILED_PRECONDITION, and has an error message that has substring "background kthread at trace line 2"
    Actual: 104-byte object <00-1E A9-3A ... 78-BC EC-83 FD-7F 00-00>, whose error message is wrong
  //test/qemu:sync_point_counts_test                                       FAILED in 3.4s
  Executed 1 out of 1 test: 1 fails locally.
  ```
- All 17 guest unit cases pass after that fix:
  ```text
  Executed 1 out of 1 test: 1 test passes.
  ```
- Initial style failures (citation form, raw clock calls, clang-tidy findings
  in the inherited skeleton):
  ```text
  INFO: Build completed, 3 tests FAILED, 159 total actions
  //tools:raw_syscalls_test                                                FAILED in 2.8s
  //tools:repo_shape_test                                                  FAILED in 30.9s
  //tools:style_checks_test                                                FAILED in 10.5s
  Executed 17 out of 179 tests: 176 tests pass and 3 fail locally.
  ```
- All 179 tools tests pass, 15 executed and the remainder cached, after fixing
  those findings:
  ```text
  Executed 15 out of 179 tests: 179 tests pass.
  ```
- The initial requested fast invocation built the benchmark but selected no
  tests, because fast selects small tests. This is not a measurement:
  ```text
  WARNING: All specified test targets were excluded by filters
  ERROR: No test targets were found, yet testing was requested
  ```
- Original journal capacity failed the pre-sync leakage check at N=10,000
  (log line 288). Its failed cell is not reported below:
  ```text
    Actual: FAILED_PRECONDITION: pre-sync leakage at trace line 23:       jbd2/vdb-8-609     [000] .....         1835: jbd2_start_commit: dev 253,16 transaction 5 sync 0
  ```
- All ext4 and xfs cells below, then failure to enable the required btrfs
  tracepoint (log line 808):
  ```text
    Actual: NOT_FOUND: openat(-100, /sys/kernel/tracing/instances/sync_point_cost/events/btrfs/btrfs_sync_log_enter/enable): No such file or directory [rus.har.mn/dcfs/status/errno='ENOENT']
  ```
- Subsequent run with btrfs dynamic probes on Linux v6.18, measuring btrfs
  N=1 and N=100 cleanly twice, and tripping the section 4.3 fail-closed check
  at N=10,000 creates arm A (log line 1190):
  ```text
    Actual: FAILED_PRECONDITION: background workqueue at trace line 8703:     kworker/u4:0-12      [000] .....       162017: workqueue_execute_start: work struct 000000007d895dc2: function btrfs_preempt_reclaim_metadata_space [btrfs]
  ```

The measurement invocation adds `--test_size_filters=large` to
`--config=fast`, explicitly selecting this manual large-tier benchmark.
An ext4 256 MiB journal replaces the default 64 MiB journal after the first
run detected a setup commit. Transaction capacity scales with journal size
(`fs/jbd2/journal.c:1411`, `jbd2_journal_get_max_txn_bufs`, Linux v7.3-rc7).
This is a setup change, not relaxation of the pre-sync leakage check. The
XFS log is 256 MiB as required by the protocol. The descriptor limit is raised,
both soft and hard, to at least N+64 before opening the directories;
`RaiseDescriptorLimit` checks fs.nr_open first and reports refused limits.

For btrfs, Linux v6.18 has no static `btrfs:btrfs_sync_log_enter` and its
`btrfs:btrfs_transaction_commit` lacks a transaction state field
(`include/trace/events/btrfs.h:183`, Linux v6.18,
`btrfs_transaction_commit`). The guest boots Alpine
`6.18.60-0-virt` with `CONFIG_KPROBE_EVENTS=y` (`third_party/linux/README.md`).
The benchmark uses tracefs dynamic events under group `dcfs_sp`
(`Documentation/trace/kprobetrace.rst:27`, Linux v6.18):
- `p:dcfs_sp/sp_sync_log btrfs_sync_log` at `fs/btrfs/tree-log.c:3313`
  (Linux v6.18, `btrfs_sync_log`): entered once per log-tree sync from
  `btrfs_sync_file` (`fs/btrfs/file.c:1770`, `btrfs_sync_file`), counting exact
  directory fsync log syncs.
- `r:dcfs_sp/sp_commit btrfs_commit_transaction ret=$retval:s32` at
  `fs/btrfs/transaction.c:2180` (Linux v6.18, `btrfs_commit_transaction`):
  returns 0 on the path through `TRANS_STATE_COMPLETED`
  (`fs/btrfs/transaction.c:2571`, `btrfs_commit_transaction`) and also for
  a caller that joins an already-running commit
  (`fs/btrfs/transaction.c:2248-2270`, `btrfs_commit_transaction`);
  aborts return an error code via the `cleanup_transaction` call at
  `fs/btrfs/transaction.c:2611` (`btrfs_commit_transaction`). A joiner's zero
  return fires this probe but not the static `btrfs_transaction_commit`
  tracepoint (completed path `fs/btrfs/transaction.c:2585`,
  `btrfs_commit_transaction`; abort path `fs/btrfs/transaction.c:2070`,
  `cleanup_transaction`), so the tracepoint/probe agreement check in
  `test/qemu/guest/sync_point_counts.cc:CheckBtrfs` guards the commit count:
  any disagreement fails the run closed, and only a nonzero return (an abort)
  is flagged by the probe check itself.
- Dynamic probe health is checked against `/sys/kernel/tracing/kprobe_profile`
  (`Documentation/trace/kprobetrace.rst:177`), failing closed on any missed
  hits.
- Block I/O filters trace `/dev/vdb` device major/minor from
  `stat(kDevice).st_rdev` because `stat(work.root).st_dev` on btrfs is an
  anonymous device (major 0). Writeback BDI resolves through
  `/sys/fs/btrfs/<uuid>/bdi` (`fs/super.c:1839`, Linux v6.18,
  `super_setup_bdi`). Client page accounting ignores `btree_inode` (`ino=1`,
  `include/uapi/linux/btrfs_tree.h:129`, `BTRFS_BTREE_INODE_OBJECTID`)
  writeback and tracks user files (`ino >= 256`,
  `include/uapi/linux/btrfs_tree.h:118`, `BTRFS_FIRST_FREE_OBJECTID`).
- Intra-directory unlink and rename on Linux v6.18: `btrfs_record_unlink_dir`
  assigns `last_unlink_trans` on the unlinked file at
  `fs/btrfs/tree-log.c:7810` (`btrfs_record_unlink_dir`), not on the parent
  directory; for rename, `btrfs_rename` records the unlink only across
  differing parent directories (`fs/btrfs/inode.c:8548-8550`,
  `btrfs_rename`). Thus, directory fsync does not force a full transaction
  commit (`fs/btrfs/tree-log.c:6931`, `btrfs_log_inode`) and logs to the
  log-tree (`btrfs_sync_log`) for both C and U.

## Exact counts and reported context

All rows below passed both runs' trace-loss, setup-leakage, background-work,
count-rule and two-run-equality checks. Each exact value is shared by the
two runs. A/B denotes the two strategies, not the two repetitions. Every
unlisted filesystem-event count is zero. Client sectors/pages are exact:
**A = 0/0; B = 8192/1024 in every measured row**.

Metadata bios/sectors are **reported**, not deciding. The wall columns give
run 1 and run 2 in milliseconds, **context only**: no comparison or bound
uses them. The source-read ext4 B preflush bound is **1..3**, checked by
`test/qemu/guest/sync_point_counts.cc:CheckSyncCounts` on every repetition.

### Provenance

The ext4 and xfs tables are from the second run (256 MiB ext4 journal), with
code as committed by `c6349cb7c` (the parser skeleton and benchmark of
`55d527762`, plus the 256 MiB journal setup change). The btrfs table is from
the third run (dynamic probes), with code as committed by `7af786475`. The
third run reran every ext4 and xfs cell before measuring btrfs, and every
exact count matched the second run exactly: ext4 commits 1, tails 0, FUA 1,
and metadata 7/56 (N=1), 127/1016 (N=100), 11307/90456 (N=10,000) for A and
12/96, 252/2016, 22568/180544 for B; xfs forces 2, FUA 1, and metadata 1/4,
1/6, 3/131, 3/132, 196/12503, 196/12504 (N=1 C, N=1 U, N=100 C, N=100 U,
N=10,000 C, N=10,000 U), identical for A and B. The only differences are the
reported (non-exact) ext4 B preflush at N=1 (second run C 2/1, U 1/2; third
run C 1/2, U 1/1) and the wall times, which are context only. The exact-count
match also confirms that the style-only parser decomposition changed no
counts.

### ext4

Second run; code as committed by `c6349cb7c`.

Every row has exact A/B journal commits **1/1**, tail updates **0/0**, and
FUA bios **1/1**. Exact A preflush is **1**. The B preflush column is
**reported**, with the two repetitions shown separately. No I/O or further
commit occurred after the first directory fsync boundary.

| N | Mix | B preflush r1/r2 (reported) | Bound | Exact equality A/B | Metadata bios/sectors A (reported) | Metadata bios/sectors B (reported) | Wall A r1/r2 ms (context) | Wall B r1/r2 ms (context) |
|---|---|---|---|---|---|---|---|---|
| 1 | C | 2/1 | pass/pass | yes/yes | 7/56 | 12/96 | 7.773416/4.792796 | 14.313841/10.347498 |
| 1 | U | 1/2 | pass/pass | yes/yes | 7/56 | 12/96 | 20.960368/22.323374 | 14.988467/10.410937 |
| 100 | C | 1/1 | pass/pass | yes/yes | 127/1016 | 252/2016 | 9.886063/7.047383 | 15.096988/20.467597 |
| 100 | U | 1/1 | pass/pass | yes/yes | 127/1016 | 252/2016 | 8.627020/7.258299 | 18.644655/15.998970 |
| 10000 | C | 1/1 | pass/pass | yes/yes | 11307/90456 | 22568/180544 | 286.994227/341.074524 | 423.109009/382.907844 |
| 10000 | U | 1/1 | pass/pass | yes/yes | 11307/90456 | 22568/180544 | 216.211554/274.395183 | 248.508380/232.915413 |

The metadata columns have identical reported values in both repetitions;
their equality is not an assertion the benchmark uses to pass.

### xfs

Second run; code as committed by `c6349cb7c`.

Every row has exact A/B log-force events **2/2** (one force per strategy),
and FUA bios **1/1**. Preflush is exact here. No I/O or further force
occurred after the first directory fsync boundary.

| N | Mix | Preflush A/B (exact) | Exact equality A/B | Metadata bios/sectors A (reported) | Metadata bios/sectors B (reported) | Wall A r1/r2 ms (context) | Wall B r1/r2 ms (context) |
|---|---|---|---|---|---|---|---|
| 1 | C | 1/1 | yes/yes | 1/4 | 1/4 | 2.548226/2.757605 | 14.557565/13.087507 |
| 1 | U | 1/1 | yes/yes | 1/6 | 1/6 | 6.692493/3.984521 | 13.846624/15.139009 |
| 100 | C | 2/2 | yes/yes | 3/131 | 3/131 | 5.297883/6.135295 | 21.089549/19.944851 |
| 100 | U | 2/2 | yes/yes | 3/132 | 3/132 | 5.305238/10.369353 | 27.739425/38.048384 |
| 10000 | C | 2/2 | yes/yes | 196/12503 | 196/12503 | 90.126307/103.880456 | 89.017199/133.826067 |
| 10000 | U | 2/2 | yes/yes | 196/12504 | 196/12504 | 78.067803/93.528782 | 111.942120/66.871984 |

The metadata columns again have identical reported values in both
repetitions, but are not used for the equality assertion.

These measurements precede the subsequent style-only parser decomposition
and replacement of raw wall-clock calls with the existing monotonic-clock
syscall wrapper. The final benchmark builds and the decomposed parser's
guest unit tests pass; the full matrix was not rerun into the already-known
missing btrfs tracepoint. No post-refactor wall measurements are claimed.

### btrfs

Third run (dynamic probes); code as committed by `7af786475`.

Every measured row has exact A log syncs **N**, full commits **0**, and
preflush/FUA bios **N/N**. Arm B has exact log syncs **0**, full commits **1**
(with 1 tracepoint event), and preflush/FUA bios **1/1**. Arm B ran with root
fsync on all rows.

| N | Mix | A log syncs / preflush / FUA (exact) | B commits / preflush / FUA (exact) | Exact equality A/B | Metadata bios/sectors A (reported) | Metadata bios/sectors B (reported) | Wall A r1/r2 ms (context) | Wall B r1/r2 ms (context) |
|---|---|---|---|---|---|---|---|---|
| 1 | C | 1 / 1 / 1 | 1 / 1 / 1 | yes/yes | 5/136 | 14/400 | 6.442040/4.118020 | 13.263763/13.831091 |
| 1 | U | 1 / 1 / 1 | 1 / 1 / 1 | yes/yes | 5/136 | 14/400 | 4.820246/5.009591 | 15.100437/13.370547 |
| 100 | C | 100 / 100 / 100 | 1 / 1 / 1 | yes/yes | 736/21152 | 32/976 | 518.663342/431.374286 | 18.908927/14.923430 |
| 100 | U | 100 / 100 / 100 | 1 / 1 / 1 | yes/yes | 734/21088 | 32/976 (r1), 34/1040 (r2) | 458.360245/390.732069 | 14.214613/18.819827 |
| 10000 | C | tripped fail-closed check | not run | not checked | not measured | not measured | not measured | not measured |
| 10000 | U | not run | not run | not checked | not measured | not measured | not measured | not measured |

The metadata columns again have identical reported values in both repetitions
except for B N=100 U (which differed by 2 metadata bios and 64 sectors).
Metadata counts are reported, not deciding.

## Checks that tripped and capture limitation

1. The new unit regression intentionally failed first: the parser accepted
   an otherwise valid trace without `first_done`. The parser now refuses
   that trace, so the remaining-N-minus-one check cannot be silently skipped
   (`SyncTraceTest.RequiresFirstDirectoryBoundaryToVerifyRemainingCalls`).
2. The first actual benchmark run failed section 4.3's **pre-sync leakage**
   check (the capture above, log line 288): ext4 N=10,000 C A, trace line
   23, `jbd2_start_commit`, transaction 5, sync 0. The 256 MiB journal run
   passed this case twice. Nothing from that failed measurement is included
   in the tables.
3. The second benchmark run failed **required trace capture setup** (the
   capture above, log line 808): btrfs N=1 C A, `SetUpTrace` could not open
   `events/btrfs/btrfs_sync_log_enter/enable` (ENOENT). No static event
   exists at v6.18.
4. The third benchmark run, with dynamic tracefs kprobes on Linux v6.18,
   measured btrfs cleanly twice for N=1 and N=100, then tripped section 4.3's
   **background workqueue** fail-closed check at btrfs N=10,000 C A (the
   capture above, log line 1190):
   `test/qemu/guest/sync_point_counts.cc:CheckWorker`,
   trace line 8703: `function btrfs_preempt_reclaim_metadata_space [btrfs]`.
   Under 10,000 directory mutations and sequential directory fsyncs without
   a transaction commit, uncommitted metadata reservations in memory exceed
   the clamped free-space threshold in `need_preemptive_reclaim`
   (`fs/btrfs/space-info.c:1036`, Linux v6.18, `need_preemptive_reclaim`),
   queuing preemptive metadata space reclaim on the system workqueue.
   In accordance with rule S4.3, the benchmark failed closed; no count from
   that tripped cell is reported.

## Answer to russ

In exact counts, per-directory fsync does not add journal commits or FUA
bios on ext4 and xfs: A and B each issue one journal commit or one log force
and one FUA bio, even at 10,000 directories; the remaining 9,999 directory calls
do no I/O. A writes zero client sectors and pages, whereas B writes 8,192
sectors and 1,024 pages. A nevertheless makes N fsync calls, while B makes one
syncfs and one fstatvfs call on these two filesystems.

On btrfs, per-directory fsync does not commit the running transaction: each
directory fsync syncs its log tree, requiring N `btrfs_sync_log` calls and N
pairs of preflush and FUA barrier bios (measured: $2N$ barriers for Arm A at
N=1 and N=100, vs 2 barriers for Arm B). At N=100, Arm A issues 200 barrier
bios while Arm B issues 2. At N=10,000 no count was taken: arm A's run
tripped the fail-closed check, because 10,000 directory fsyncs with no
transaction commit keep enough metadata reserved that btrfs schedules
`btrfs_preempt_reclaim_metadata_space` in the window
(`fs/btrfs/space-info.c:1036`, Linux v6.18, `need_preemptive_reclaim`). The
exact counts above (arm A's measured barriers at N=1 and N=100 are $2N$,
arm B's stay at 2) are the evidence for the entry's btrfs clause ("if
btrfs's per-directory log-tree
syncs are too costly at large counts"); whether that cost is too much, and
what to do about it within the design (ordering, spreading the fsyncs over
periods), is the design's decision under the 25.28f entry, not this note's.
