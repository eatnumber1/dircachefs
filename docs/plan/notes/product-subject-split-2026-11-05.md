# Product work by subject, 2026-11-05

How dcfs product work splits into subjects, which subjects get their own
sub-foreman, the order they start in, and what Brooks (foreman-15, product)
holds itself. Row F297; the brief is
[efforts/product/brief.md](../efforts/product/brief.md). Brooks proposed it;
Main approved it on 2026-11-05 with the changes under "Decisions", and this
text carries them.

russ's ruling this answers (2026-11-05): "a balanced tree of foremen is not
a goal. We want subject matter experts and to use the subject matter
expertise to tailor the foreman's context to be good at that subject. Some
subjects will just have more work in DCFS than other subjects, and I would
expect our tree of foremen to be more heavily weighted towards those subject
matter experts."

## Decisions (Main, 2026-11-05)

Brooks reports to Main, so these are Main's decisions:

1. The write-through protocol has exactly one owner, durability (subject
   2): its phases, the dirty set, sync points and ordering invariants.
   Namespace operations are callers of the protocol: subject 1 owns their
   observable semantics (behave like the backing), not the protocol's
   ordering rules.
2. A seventh subject, performance and measurement: `bench/`, latency and
   throughput targets, regression measurement, and proving that the
   concurrency architecture pays. Brooks holds it at first; it gets its own
   sub-foreman when the concurrency work starts.
3. The `dcfs.tla` split (12.26 item 5) is Brooks's first model step after
   the moratorium lifts.
4. Phase 25's quality conversions of product code: Brooks orders them
   against subject slices and runs them on workers until a clang-tooling
   foreman exists.
5. The sharing stands: identity under Liskov; the kernel boundary with file
   semantics.
6. When the moratorium lifts, Liskov becomes the namespace sub-foreman and
   Brooks launches the durability sub-foreman (its brief in the
   repository, registered under Brooks; Lamport launches and tracks it).
7. The rules russ set on 2026-11-05 reach the subjects' contexts as Church
   (rules, foreman-14) lands them in `docs/rules/`.

## Sources and how the work was counted

- Open plan steps: a read-only survey of `docs/plan/README.md` and every
  phase file (openai/gpt-6.1-sol on a free route, 2026-11-05), checked by
  Brooks against the phase headings. The survey skipped phases 22-24
  because the README marks them done; their open steps (22.7, 23.12,
  23.13, 23.15, 23.17, 23.19, 24.1-24.10) were added from the phase files.
- Open rows: `docs/plan/followups.tsv` at `10807b3b`, status starting
  `open`. The owner column gives 13 rows in the product backlog and 13
  owned by Liskov (foreman-7); a free-route survey sorts product rows held
  by other owners.
- Order: the plan README's milestone section (approved by russ 2026-10-24),
  which puts the found protocol defects (24.9, 24.10, 24.8, 24.7) first and
  M1's model and durability work after the harness and quality items.
- "Steps" counts plan entries, not effort; a step can be one slice or ten.
  The counts are what the plan holds today, not an estimate of time.

## The coupling that shapes the split

Two files carry nearly every subject: `formal/dcfs.tla` (3,062 lines:
rename, the write-through protocol, access times, born-dirty creates and
timely interrupts in one module) and `dcfs/dir_cache_fs.cc` (3,307 lines,
every FUSE operation). Subjects separate cleanly by operation and by
invariant, not by file. So:

1. Each subject owns the operations and invariants named below, and the
   parts of those two files that implement them; a slice that changes a
   shared definition (a variable of `dcfs.tla`, a helper of
   `dir_cache_fs.cc` used by two subjects) is sequenced by Brooks.
2. Step 12.26 item 5 (split `dcfs.tla` into dependency-specific modules) is
   the structural fix, and Brooks proposes to bring it forward from "after
   items 1-4", as the first model step after the moratorium lifts. It costs
   no behavior and makes the subjects' model work mergeable in parallel.
3. The concurrency target in design.md ("Where dcfs is going": a worker
   pool, `FUSE_CAP_PARALLEL_DIROPS`, coroutines over io_uring) changes the
   environment of every subject's model (the "KernelDirLock is TRUE" note,
   row F326, is the first instance). Brooks holds that design, so no
   subject models a concurrency it will later have to undo.

## Subjects

### 1. Namespace and directory operations

- Covers: lookup, readdir and directory population, create, mkdir,
  unlink, rmdir, link, symlink, rename (with `RENAME_EXCHANGE`,
  `RENAME_NOREPLACE`, `RENAME_WHITEOUT`), dentries and negative entries.
  design.md: "Population policy", "`dentries`", "`directories`",
  "Completeness flags". The subject owns what each operation shows its
  caller (behave like the backing); it calls the write-through protocol and
  does not set its ordering rules, which are subject 2's.
- Models: the rename and directory actions of `formal/dcfs.tla`;
  `MC_rename*`, `MC_rename2*`, `MC_long_names`; the planned `Ideal.tla`
  of 12.16a (its first operation slices are namespace operations).
- Code: `dcfs/dir_cache_fs.cc` (`Rename`, `Unlink`, `Mkdir`, `Lookup`,
  `Readdir` and their helpers), the dentry tables of `metadata_cache.cc`.
- Open work: the P6 remainder (S6 crash cases T3; W whiteout, row F321; E
  ENOSPC/EDQUOT during a rename, row F330); rows F134, F322, F329, F475,
  F487, F160; steps 22.7 (streamed directory population, M1), 12.9
  (directory streams model), 12.16a's namespace slices. About 8 rows and 4
  steps, plus the trial's three open slices.
- Tailored context: the P6 notes (design, S1, S4, S5, S7 evidence, the
  trial evidence packet);
  `docs/plan/notes/posix-contract-sources-2026-10-10.md`; the pinned
  kernel's `fs/namei.c` (rename locking, `lock_rename`), `fs/fuse/dir.c`;
  `third_party/sibylfs` and `third_party/pjdfstest` for the contract; the
  rename failure history (the S4 xfs/btrfs extra reads, F487).
- Sub-foreman: **now**: Liskov, who holds this context already.

### 2. Durability, crashes and recovery

- Covers: the write-through protocol, its one owner: phases 1-3, the
  ordering invariants every mutating operation obeys, the dirty set and sync
  points, power loss and daemon crashes, recovery and fsck, the schema and
  its migrations, SQLite's own durability, backing distrust after errors.
  design.md: "The write-through protocol", "Row lifetime", "Crashes,
  power loss and recovery", "Sync points", "`dirty`", "The schema".
- Models: `formal/durability.tla`; the protocol, crash and sync actions of
  `dcfs.tla`; `MC_crash*`, `MC_litmus*`, `MC_borndirty*`, `MC_recovery`,
  `MC_durability`, `formal/known_bugs/`.
- Code: `sqlite.cc`, `migrate.cc`, `fsck.cc`, `schema.h`,
  `sql_statements.h`, the sync point of `dir_cache_fs.cc` (`MaybeSyncNow`),
  and the idle timer 25.28c adds (today there is none: `dir_cache_fs.h`).
- Open work: the found protocol defects, first in the milestone order
  (24.9, 24.10, 24.8, 24.7, then 24.2 with row F39); M1's 12.19, 25.28d,
  25.28f (with the 25.28f.1 measurement), 25.28c, 25.28e; 11.7, 26.25,
  25.43, 25.104; rows F150, F151, F152, F196. About 15 steps and 5 rows,
  most of them M1 or earlier: the largest subject in the near term.
- Tailored context: `docs/plan/notes/sqlite-durability-2026-10-09.md`,
  `crash-audit-25.9.md`, `crash-hoare-logic-2026-10-25.md`,
  `kernel-bugs-2026-10-09.md`; `third_party/sqlite_src` (WAL, `xSync`);
  the pinned kernel's `fs/sync.c` and each backing's fsync and error paths
  (ext4 journal abort, xfs, btrfs); the litmus configurations as the
  backing's crash-consistency contract.
- Sub-foreman: **now**, and the first new one to launch: its steps lead
  the milestone order.

### 3. Identity

- Covers: node ids and generations, file handles and connected fds, device
  ids and filesystem UUIDs, network backings, submounts and boundary stubs,
  btime, the refusal of casefold and encrypted directories.
  design.md: "Identity model", "File descriptors and handles, never
  paths", "Filesystem identity and why submounts are refused", "Boundary
  stubs", "`inodes`", "`stubs`".
- Models: `formal/ident.tla`, `formal/lifetime.tla`, `IdentTrace.tla`,
  `LifetimeTrace.tla`; `MC_ident*`, `MC_lifetime*`.
- Code: `metadata_cache.cc` (identity rows), `file_handle.cc`,
  `device_id.cc`, `mount_fds.cc`, `mounts_below.cc`, the stub paths of
  `dir_cache_fs.cc`.
- Open work: the F332 btime fix slices (S4 schema v7, S2 about 25 cases, S7),
  rows F226, F486, F323 (dcfs on overlayfs); phase 14 (14.1-14.5 need their
  closure reconciled: the README says "planned", the phase file describes 14.3
  as built; 14.9, 14.11); 23.13a-c (stubs for submounts and subvolumes, required
  for M3); 15.3, 15.4; 13.5 (shelved on a kernel patch); 16 and 14.10b (M4).
  About 14 steps and 4 rows.
- Tailored context: the btime design note and its rulings R1-R10;
  `kernel-facts.md`, `kernel-patches.md`; the pinned kernel's `fs/exportfs/`,
  `fs/fhandle.c`, `fs/fuse/inode.c` (`fuse_iget`, generations); the
  identity model's findings in `formal/README.md`.
- Sub-foreman: **shares Liskov until the F332 fix slices merge** (Liskov
  holds the btime context and S2 touches the rename paths), then its own,
  before 23.13 starts (M3).

### 4. The kernel boundary: caches, flags and requests

- Covers: what the kernel caches and when dcfs invalidates it, open flags
  and passthrough, statx, request timeouts, signals between requests,
  kernel facts dcfs relies on, out-of-band change and revalidation.
  design.md: "Out-of-band change detection", "Why the kernel is not told",
  "FUSE-only machinery is a fallback with an expiry", the passthrough
  parts of "Writable opens and file contents".
- Models: `formal/reval.tla`, `RevalTrace.tla`, `InterruptReach.tla`;
  `MC_reval*`, `MC_interrupt*`; the planned kernel-cache model of 12.20a.
- Code: `fuse_ops.cc`, `fuse_request.cc`, `session_loop.cc`, the reply and
  entry-timeout paths of `dir_cache_fs.cc`.
- Open work: M1's 12.20a/b (and 12.20c), 26.40a/b/c, 26.39, 23.19, 25.10c;
  23.12, 23.15, 23.17, 25.40, 26.42; 25.46a/b/c and 12.27d (M2); 24.3
  (M4); row F169. About 16 steps and 1 row.
- Tailored context: `kernel-cache-invalidation-2026-10-17.md`,
  `kernel-facts.md`, `kernel-patches.md`,
  `cancellation-inventory-2026-10-08.md`; the pinned kernel's
  `fs/fuse/dir.c`, `fs/fuse/file.c`, `fs/fuse/passthrough.c`,
  `fs/fuse/dev.c`; libfuse's `lib/fuse_lowlevel.c`.

### 5. File contents, attributes and credentials

- Covers: writable opens (one backing file per inode), attributes while
  open, access times, mmap after close, copy_file_range and reflinks,
  xattrs, caller credentials and killpriv, quota and ENOSPC.
  design.md: "Writable opens and file contents", "Access times",
  "Caller credentials", "Extended attributes".
- Models: the access-time actions of `dcfs.tla`, `MC_atime*`.
- Code: `backing.cc` (xattrs, reads and writes), `credentials.h`, the
  open and attribute paths of `dir_cache_fs.cc`.
- Open work: M1's 17.2f and 17.2g; 17.2d, 17.5, 25.132 with row F70,
  25.11, 25.74, 25.75; phase 18 (EDQUOT, M4). About 9 steps and 1 row.
- Tailored context: the 17.2 entries of phase 17 (killpriv V2),
  `atime-alternatives-2026-10-08.md`; the pinned kernel's `fs/attr.c`,
  `fs/xattr.c`, `security/commoncap.c`;
  `third_party/xfstests` and the differential oracle against a native twin.
- Sub-foreman: subjects 4 and 5 **share one** ("kernel boundary and file
  semantics") until either grows past the other's size; they meet at the
  same kernel files (`fs/fuse/file.c`) and the same differential tests.
  Its launch follows the durability sub-foreman's, since its M1 steps
  (12.20a, 26.40) come after 25.28 in the milestone list.

### 6. Mount, lifecycle and deployment

- Covers: `mount.dcfs`, mount options, daemonization, logging, the
  instance lock, startup and shutdown, cache placement and permissions,
  the cache on tmpfs.
  design.md: "Startup and shutdown", "The wrapper", "Logging".
- Models: `formal/instance.tla`, `MC_instance*`.
- Code: `mount_dcfs.cc`, `mount_options.cc`, `main.cc`, `instance_lock.cc`,
  `remount.cc`, `umount_helper.cc`.
- Open work: 26.47 (M0), 26.46, 26.14b, 25.42, 26.38 (M3), 27.1 and 27.2
  (M2.5), the release work of M4 and M5 (19, 21.2). About 8 steps.
- Sub-foreman: **not yet**; Brooks dispatches its steps directly until
  M2.5 begins.

### 7. Performance and measurement

- Covers: the product's purpose, "behave like the backing, only faster":
  latency and throughput targets against the backing, regression
  measurement, request and backing-call budgets, bounded memory, and
  proving that the concurrency architecture pays. design.md: "Behave like
  the backing, only faster", "Bounded memory".
- Models: the per-request cost invariants of 12.20c; the worst-case cost
  search of 12.22.
- Code: `bench/` (`dcfs_bench.cc`, `dm_delay.cc`, `tree.cc`), the budget
  files (`test/qemu/guest/syscall_budgets.txt`, `request_budgets.txt`;
  26.41 renames the first to `backing_budgets.txt`), the slope tests.
- Open work: 26.41 (exact operation counts, complexity families,
  query-plan checks, allocation bounds), 17.4 (metadata-storm CPU
  profile), 12.22, 12.23 (static complexity), 25.28f.1 (dirty-directory
  fsync cost), 27.2's measurement, phase 20 (statistics, design first).
  About 8 steps.
- Tailored context: `performance-budgets-history-2026-10-17.md`,
  `perf-spike-2026-10-24.md`; phase 10's baseline and the readdir history
  in `docs/plan/log.md`.
- Sub-foreman: **not yet**; Brooks holds it until the concurrency work
  starts.

## Product work outside the subjects

These change product code or product models but are not a subject's
design work. The owners below are Brooks's proposal except where a
decision above settles them.

- Phase 12's model infrastructure: trace validation (12.10, 12.11b/c,
  row F185) is Floyd's (tracing); model closure under the workload is
  Hoare's (tests); symmetry, operator profiling and spec checks (12.13b,
  12.26 items 1-2, 12.27, 12.29) belong with them as checker work. Brooks
  keeps the model family's semantics: 12.16a/b (the ideal filesystem and
  refinement), 12.21 (the environment register: models include their
  environment), 12.15, 12.26 item 5 (the split), and row F177 (the model
  says which backing calls reach the backing).
- Phase 25's quality conversions of product code (25.16, 25.20, 25.25,
  25.35-25.38, 25.41, 25.66, 25.103, 25.113, 25.114, 25.116, 25.141,
  25.145, 25.146, rows F83, F84, F176; also 26.11): about 20 steps, no
  owner today. Brooks orders them against subject slices and runs them on
  workers until a clang-tooling foreman exists (decision 4).
- Product test infrastructure (5.9, 5.17, 7.x, 8.2d, 26.43, the
  external suites F420 and F422) stays with Hoare and the test-speed
  backlog.

## What Brooks holds

- Coherence of `docs/design.md`, `docs/philosophy.md`, the model family
  and the behave-like-the-backing contract; the deciding word on a design
  conflict between subjects; the order of slices that touch shared
  definitions.
- The concurrency architecture (worker pool, parallel directory
  operations, coroutines over io_uring, row F333): a design note and model
  before any subject builds on it, after M1.
- The model family's semantics steps listed above; subject 6 until M2.5;
  subject 7 until the concurrency work starts.

## Order

1. When the moratorium lifts: Liskov becomes the namespace sub-foreman
   (identity shared), and Brooks launches the durability sub-foreman,
   whose first slices are the found protocol defects 24.9 and 24.10, in
   milestone order.
2. Brooks's first model step after the lift: 12.26 item 5, the split of
   `dcfs.tla`, so 1's two sub-foremen stop colliding in one module.
3. The kernel-boundary-and-file-semantics sub-foreman, when M1 reaches
   12.20a and 17.2f.
4. Identity gets its own sub-foreman when the F332 fix slices have merged,
   before 23.13.
5. Mount and lifecycle at M2.5; performance and measurement when the
   concurrency work starts.
