# Sync-point cost: ext4 and xfs measured; btrfs capture blocked

Measured by: OpenAI GPT-6.1 Sol, 2026-11-10.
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
ext4 and xfs B ran **without** root fsync. Btrfs B did not run; the code
selects its root-fsync arm using that same production predicate, not a
benchmark-specific filesystem table.

Captures made through the Bazel gate, with `--test_output=errors` and stdout
and stderr redirected at invocation time:

- `.review/25.28f.1-unit-red.log`: failing-first parser test.
- `.review/25.28f.1-unit-green.log`: subsequent guest unit-test pass.
- `.review/25.28f.1-unit-refactor.log`: regression tests caught a changed
  error-message separator during the style refactor; fixed without changing
  the tests' expected messages.
- `.review/25.28f.1-unit-refactor-green.log`: all 17 guest unit cases pass
  after that fix.
- `.review/25.28f.1-tools.log`: initial style failures (citation form, raw
  clock calls, clang-tidy findings in the inherited skeleton).
- `.review/25.28f.1-tools-green.log`: all 179 tools tests pass, 15 executed
  and the remainder cached, after fixing those findings.
- `.review/product/25.28f.1-run-filtered.log`: the initial requested fast
  invocation built the benchmark but selected no tests, because fast selects
  small tests. This is not a measurement.
- `.review/product/25.28f.1-run.log`: original journal capacity failed the
  pre-sync leakage check at N=10,000. Its failed cell is not reported below.
- `.review/product/25.28f.1-run-journal256.log`: all ext4 and xfs cells below,
  then failure to enable the required btrfs tracepoint. These tests executed;
  the capture contains the guest boot and both fresh repetitions, not a
  cached test result.

The measurement invocation adds `--test_size_filters=large` to
`--config=fast`, explicitly selecting this manual large-tier benchmark.
An ext4 256 MiB journal replaces the default 64 MiB journal after the first
run detected a setup commit. Transaction capacity scales with journal size
(`fs/jbd2/journal.c:1411`, jbd2_journal_get_max_txn_bufs, Linux v7.3-rc7). This is
a setup change, not relaxation of the pre-sync leakage check. The XFS log
is 256 MiB as required by the protocol. The descriptor limit is raised,
both soft and hard, to at least N+64 before opening the directories;
`RaiseDescriptorLimit` checks fs.nr_open first and reports refused limits.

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

### ext4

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

| N | Mix | A counts | B counts and root-fsync arm | Exact equality | Reported metadata | Wall context |
|---|---|---|---|---|---|---|
| 1 | C | unavailable: trace setup failed | not run | not checked | not measured | not measured |
| 1 | U | not run | not run | not checked | not measured | not measured |
| 100 | C | not run | not run | not checked | not measured | not measured |
| 100 | U | not run | not run | not checked | not measured | not measured |
| 10000 | C | not run | not run | not checked | not measured | not measured |
| 10000 | U | not run | not run | not checked | not measured | not measured |

## Checks that tripped and capture limitation

1. The new unit regression intentionally failed first: the parser accepted
   an otherwise valid trace without `first_done`. The parser now refuses
   that trace, so the remaining-N-minus-one check cannot be silently skipped
   (`SyncTraceTest.RequiresFirstDirectoryBoundaryToVerifyRemainingCalls`).
2. The first actual benchmark run failed section 4.3's **pre-sync leakage**
   check: `.review/product/25.28f.1-run.log:288`, ext4 N=10,000 C A,
   trace line 23, `jbd2_start_commit`, transaction 5, sync 0. The 256 MiB
   journal run passed this case twice. Nothing from that failed measurement
   is included in the tables.
3. The next benchmark run failed **required trace capture setup**:
   `.review/product/25.28f.1-run-journal256.log:808`, btrfs N=1 C A,
   `SetUpTrace` could not open
   `events/btrfs/btrfs_sync_log_enter/enable` (ENOENT). No btrfs window
   was measured. This is not a clean zero-event result.

The research note explicitly cites Linux v7.3-rc7 for its event definitions,
but the guest boots 6.18.60-0-virt. Source read from the approved Linux tree
from `include/trace/events/btrfs.h:183-202` (Linux v6.18,
btrfs_transaction_commit) confirms that v6.18 has
no `btrfs_sync_log_enter`, and its `btrfs_transaction_commit` takes only
`fs_info`, printing root and generation, not the state field used by the
note's six-state/full-commit rules. The guest's missing tracepoint is
observed directly; that source check explains why assuming the newer
tracepoint interface is unsafe. No kprobe substitute, kernel change, or
weaker count rule was introduced. Completing the btrfs part needs an
approved capture protocol for the actual guest kernel (or a kernel with
the required tracepoints).

## Answer to russ

In exact counts, per-directory fsync does not add journal commits or FUA
bios on the measured ext4 and xfs cases: A and B each issue one journal
commit or one log force and one FUA bio, even at 10,000 directories; the
remaining 9,999 directory calls do no I/O. A writes zero client sectors
and pages, whereas B writes 8,192 sectors and 1,024 pages. A nevertheless
makes N fsync calls, while B makes one syncfs and one fstatvfs call on these
two filesystems. These are different costs, not a wall-clock claim that
one is slower. Btrfs's large-count log-tree cost clause is **undetermined**:
no valid btrfs counts were captured, so neither meeting nor rejecting that
clause is supported by this measurement.
