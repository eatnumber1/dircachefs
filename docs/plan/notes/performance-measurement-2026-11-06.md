# Performance and measurement: what to measure, which bounds (2026-11-06)

Brooks (foreman-15) holds subject 7 of the
[subject split](/docs/plan/notes/product-subject-split-2026-11-05.md),
performance and measurement, until the concurrency work starts. This note is
the subject's first deliverable: the quantities that decide whether dcfs keeps
its purpose, the bound each is held to, where the bound is a property the model
states first, and the order of the steps that build them. It plans; each step's
phase entry keeps its own scope.

## 1. The claim being measured

`docs/design.md`, "Behave like the backing, only faster": dcfs gives the
backing's results, and is faster. Two more sentences of the design bound the
cost: "Bounded, not small" (the same section) and "Bounded memory" (a request's
working memory is O(1) in the size of what it touches). So a measurement
answers one of three questions:

1. **Same work, or less?** What dcfs asks of the backing, and of the kernel
   through FUSE, for each operation, against what the operation needs.
2. **Bounded?** How each cost grows with the size of the directory, file or
   dirty set it touches.
3. **Faster?** Wall-clock time against the backing alone, and against main.

Questions 1 and 2 have exact answers: counts that host load does not move.
Question 3 does not. On 2026-11-07, on benchmark 25.28f.1, russ ruled:
"Remember, it must not be load dependent"; and, asked whether that covers every
performance report, chose "Only deciding measures": a measure that decides a
design or gates a merge is an exact count that host load cannot move;
wall-clock time (question 3) may be reported but never decides. The budget
history
([performance-budgets-history](/docs/plan/notes/performance-budgets-history-2026-10-17.md))
found that every real regression so far was caught by an exact count, a slope
test or a cost comparison against native, and that every failure of a per-test
CPU-time, wall-time or `/sys/block` completion budget in a gate was noise from
host load, request merging, timed loops or timer-driven kernel work (not
submission-time counts taken in a benchmark with timer-driven work deferred and
checked fail-closed). So exact counts are the deciding measures (design choices
and merge gates), and wall-clock time is a report.

## 2. The quantities and their bounds

| Quantity | Bound | Held by | Model first? | Step |
|---|---|---|---|---|
| FUSE requests per operation | exact count, pinned | `request_budgets.txt` | no: the kernel's choice, recorded | 26.41 item 1 |
| Backing operations per operation, by kind and costly field | exact count, pinned; zero for a warm hit | `syscall_budgets.txt`, renamed `backing_budgets.txt` | yes: each model action declares its backing calls (12.21's abstraction map); 12.20c's cost invariants | 26.41 items 1, 1a, 1c |
| fsync, syncfs and WAL fsyncs per sync point | exact: one fsync per dirty directory plus one WAL fsync, however many mutations each directory had; syncfs only on FUSE_SYNCFS | `backing_budgets.txt`, the slope tests | yes: 25.28f's per-directory durable step and ClearDirty guard; the count as a 12.20c cost invariant | 25.28f, 26.41 item 1 |
| SQLite commits per request | exact count, pinned | the step counters | yes: 12.20c's per-request commit counter | 12.20c, 26.41 item 1 |
| SQL statements and `sqlite3_stmt_status` counters | exact count, pinned | the step counters | no | 26.41 items 1, 3a |
| Growth with size, per operation class | exactly collinear at geometric sizes (10 to 10,000 or more), slope a and constant b pinned, a = 0 for constant operations | the slope tests | model later: after M3, 12.22 item 1 has TLC prove `cost <= f(size)` in bounds or return the worst state, beyond 26.41's families | 26.41 items 2, 2a; 12.22 |
| Worst-case inputs | each operation has a listed worst-case family; a search finds the unlisted ones | the slope tests | model later: the worst state from 12.22 item 1 becomes a named family | 26.41 item 2a; 12.22 |
| Query plans | no full-table SCAN without a recorded reason | the query-plan check | no | 26.41 item 1b (merged, `bcdcb173`) |
| Working memory per request | zero slope in allocations or peak bytes between two sizes | allocation counts | yes: the model bounds the items buffered per request (`formal/README.md`, "Changing the model") | 26.41 item 3b |
| Device I/O dcfs causes | per-test gates count at the syscall layer (not `/sys/block` completions); kernel-cost design benchmarks count submission-time bios (`block:block_bio_queue` flags and sectors), filesystem commits and client data writeback (`REQ_META`-filtered write sectors and `writeback:writeback_single_inode`) with timer-driven work deferred and checked fail-closed | the cgroup and `/sys/block` counts redefined (gates); tracefs (`25.28f.1`) | no | 25.28f.1; 26.41 item 6 |
| CPU work | instructions retired, in a few dedicated scenarios; unheld without a PMU | the benchmark scenarios | no | 26.41 item 3; 17.4 |
| Wall clock against main | a ratio from interleaved A/B runs on one host; reported only, never decides a design or gates a merge | the A/B benchmark | no | 26.41 item 4 |
| Wall clock against the backing | a ratio per scenario, reported only, never decides or gates; the deciding measure is question 1's exact count (a warm hit makes no backing call) | `bench/` as it is today | no | none yet |
| Throughput with concurrent requests | to be decided with the concurrency design (row F333) | | yes: the concurrency design's model | after M1 |

"Model first" means the bound is a property of the protocol, so the model
states it as an invariant before a test holds the code to it, and trace
validation ties the two. "Model later" rows start with their test, and the
model's search joins them when its step comes. The other rows are properties of
the code alone and start with their test.

## 3. What is not measured

- No per-test CPU-time or block-layer I/O budget gates a merge (26.41 item
  5); the history note found that none ever caught a regression.
- No wall-clock threshold gates a merge; the guest's wall allowance is only a
  hang guard.
- No count that the guest kernel schedules by time (journal commits,
  writeback) is a budget (26.43).

## 4. Order

1. **25.28f.1, now (M1).** The periodic sync point's cost: per-directory
   `fsync` against one `syncfs`, on ext4, xfs and btrfs, with 1, 100 and
   10,000 dirty directories and dirty client file pages in the backing page
   cache. 25.28f, durability's M1 step (Gray), waits on it. The `fsync` and
   `syncfs` counts are known in advance (`N` against `1`); what decides the
   question is the exact counts, and for ext4's `syncfs` flushes the
   source-read bounds, of
   [sync-point-counts](/docs/plan/notes/sync-point-counts-2026-11-07.md)
   (russ, 2026-11-07: "Remember, it must not be load dependent"; "Only
   deciding measures"): client data written back, bios at submission with
   their flush and FUA flags, and journal, log and tree-log commits.
   Wall-clock time may be reported beside them but never decides. Its setup,
   capture and fail-closed checks are that note's section 4, and the plan
   entry's cases (one vCPU, overwritten client data, the two mutation mixes)
   are 25.28f's. Its benchmark runs in a guest from Brooks's shell (workers'
   sandboxes have no `/dev/kvm`); a worker writes it.
2. **12.20c (M1),** the cost invariants, after 12.20a (the kernel-boundary
   subject's).
3. **26.41 (M2),** in its approved slice order (item 6 with 1c, then 1, 2,
   2a, 3a with 3b, 4), after 24.2 merges, which durability carries (D4).
4. **17.4,** the metadata-storm CPU profile, as its entry schedules it.
5. **27.2's measurement (M2.5),** what dcfs's cache adds over the kernel's
   caches when both are in memory.
6. **12.23 after M1; 12.22 after M3;** phase 20 (statistics) design first.

Each step brings its evidence as exact counts with the commands that produced
them, kept as files beside its note.
