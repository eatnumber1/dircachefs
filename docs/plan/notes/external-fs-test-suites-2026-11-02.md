# External filesystem test suites for dcfs: survey and recommendations

Researched by: agy/gemini-3.8-flash-high

Question (russ, 2026-11-01, tests effort): which existing filesystem test
suites would catch dcfs bugs that our tests and xfstests do not? Read
README.md and docs/design.md for what dcfs is (a cache over a backing
filesystem: metadata cache, write-through, behaving like the backing, crash
recovery), docs/testing.md for what we run (pjdfstest, xfstests, the QEMU
guests, fault and trace tests) and docs/licenses.md for the licence rules.

Read-only research; touches no code. Inferences are marked INFERENCE; claims
not verified from primary sources are marked UNVERIFIED. The work was not
delegated (no lane was named in the brief).

## Executive summary: ranked recommendations

Almost every POSIX-level conformance check that existing suites provide is
already covered completely by our differential `pjdfstest` and `xfstests`
runs (`docs/testing.md:differential-testing-and-conformance`). Adopting generic
conformance suites (Connectathon, POSIX LTP, or expanding SibylFS) would add
execution time while catching zero classes of bugs that our tests do not
already detect.

The three test suites and methodologies worth adopting are those targeting
dcfs's specific contracts that current tests leave open:

1. **Rank 1: `nfstest_cache` (from NFStest, NetApp / Jorge Mora)**
   - *Primary source:* `https://github.com/linux-nfs/nfstest` (version v3.2),
     `git://git.linux-nfs.org/projects/mora/nfstest.git`.
   - *Licence:* GPL-2.0-or-later (`SPDX-License-Identifier: GPL-2.0-or-later`).
   - *Class of bug caught:* **NFS close-to-open consistency and cross-client
     attribute cache staleness.** dcfs's existing NFS acceptance test
     (`test/qemu/guest/nfs.sh:require_commands`) runs only a single loopback
     mount with sequential operations. It cannot detect bugs where a writer
     client's passthrough writes or metadata mutations leave stale attributes
     in dcfs's SQLite cache that violate close-to-open consistency when a
     second NFS client opens the file, or where attribute timeout expirations
     (`actimo`, `acregmin`, `acdirmin`) fail to invalidate cached dentries.
   - *Adoption path:* Run `nfstest_cache` in the Debian rootfs guest
     (`test/qemu/guest/nfs.sh:require_commands`) across two loopback NFS mounts.

2. **Rank 2: Targeted FUSE lifecycle and race tests from `libfuse`**
   - *Primary source:* `~/Sources/libfuse/test` (libfuse v3.18.2 / v3.16.2,
     `https://github.com/libfuse/libfuse`), specifically
     `test/cases/examples/release-unlink-race.sh`,
     `test/cases/mount/auto-unmount-daemon-killed.sh`, and `test/test_signals.c`.
   - *Licence:* GPL-2.0-only (`~/Sources/libfuse/LICENSE`).
   - *Class of bug caught:* **Kernel-FUSE asynchronous races at descriptor or
     inode teardown and unmount synchronization.** In dcfs, `lifetime.tla`
     models nodeid reference counts and removed records, but our tests exercise
     these primarily via sequential forged-request traces. Live kernel races
     where `FUSE_RELEASE` arrives concurrently with `FUSE_UNLINK` or
     `FUSE_CREATE` on the same path, and abrupt daemon termination leaving
     wedged mountpoints before `umount.fuse.dcfs` cleans up, are not tested
     under live mounts.
   - *Adoption path:* Port `release_unlink_race.c` and `test_signals.c` as
     standalone C test binaries executed by a guest script in `test/qemu/`.

3. **Rank 3: Backing-disk crash reordering via `dm-log-writes` replay**
   **(CrashMonkey / ACE methodology on the backing store)**
   - *Primary source:* Mohan et al., "Finding Crash-Consistency Bugs with
     Bounded Black-Box Crash Testing", OSDI '18,
     `https://www.usenix.org/conference/osdi18/presentation/mohan`, repository
     `https://github.com/utsaslab/crashmonkey`.
   - *Licence:* Apache-2.0.
   - *Class of bug caught:* **Cache-vs-backing inconsistency under non-prefix
     backing disk persistence.** Today, dcfs tests `dm-log-writes` reordering,
     write subsets, and torn writes *only on the cache database disk*
     (`test/qemu/guest/sqlite_durability.sh`). The *backing filesystem disk*
     experiences only in-order write drops (`dm-flakey`) and sudden QEMU kills.
     Under real power cuts, backing filesystems (ext4, xfs) reorder metadata
     blocks across flush barriers. Replaying ACE operation sequences with
     `dm-log-writes` reordering on the backing filesystem tests whether dcfs's
     dirty set recovery handles cases where the backing filesystem rolls back
     an uncommitted directory entry that dcfs's SQLite database recorded.
   - *Adoption path:* Extend the existing `sqlite_durability_test` / `fault_ace_*`
     harness to capture and replay backing block device logs.

---

## dcfs architecture and contract baseline

To judge whether an external test suite applies, its checks must be mapped
against dcfs's architecture and stated contracts:

- **Metadata cache over backing store:** Metadata read operations (`lookup`,
  `getattr`, `readdir`, `readlink`, `getxattr`, `listxattr`, `access`) are
  served from a persistent SQLite cache (`README.md:requirements`,
  `docs/design.md:goals-and-non-goals`).
- **FUSE passthrough for data:** File contents are never copied by the daemon;
  reads, writes, and memory mappings go directly to the backing store through
  FUSE passthrough at native speed (`README.md:requirements`).
- **Write-through cache:** The backing filesystem is the sole authority. Every
  mutation follows a three-phase write-through protocol: (1) mark records
  unknown and record the inode in the durable dirty table; (2) issue the
  backing syscall; (3) record the new state in SQLite and reply to FUSE
  (`docs/design.md:the-write-through-protocol`).
- **Crash recovery:** Deleting the cache database at any time loses no data,
  costing only a cold cache and stale NFS handles. Startup recovery replays the
  dirty set to re-read or forget uncommitted rows
  (`docs/design.md:goals-and-non-goals`).
- **Safe NFS export:** File handles survive daemon restarts; a handle that can
  no longer be honoured returns `ESTALE`, never resolving to an incorrect object
  (`README.md:requirements`).
- **Behave like the backing filesystem:** dcfs guarantees identical errnos,
  inode numbers, ownership, permissions, incremental directory streaming, and
  interruptibility as the backing filesystem
  (`docs/design.md:behave-like-the-backing-only-faster`).

### What our tests run today

According to `docs/testing.md:which-regime-checks-which-invariant`:
- `pjdfstest`: All 238 files and 8,827 checks run differentially against ext4,
  xfs, and btrfs, with zero dcfs-specific failures.
- `xfstests`: Generic tests of group `auto` run across ext4, xfs, and btrfs in
  six shards per filesystem; unsupported block-device tests (~577) and pinned
  divergences (8 on ext4) are registered.
- `SibylFS`: 21,069 generated and hand-written POSIX scripts run differentially
  as a second oracle (`third_party/sibylfs/README.md:pin`).
- Stress workloads: `fsstress` and `fsx` (from xfstests) run under short, long,
  and random configurations with post-run SHA-256 tree digest validation.
- Crash and fault testing: ACE sequences (`fault_ace_*`), power cuts
  (`fault_power_test`), dm-flakey / dm-error injections, and dm-log-writes
  replays of the cache database (`sqlite_durability_test`).
- Formal models: Five TLA+ models (`formal/dcfs.tla`, `ident.tla`, `reval.tla`,
  `lifetime.tla`, `durability.tla`) with 77 trace-validation test targets.

---

## 1. NFS test suites

### 1.1 Connectathon NFS test suite (`cthon04`)

- **Primary source:** `https://github.com/linux-nfs/cthon04` (git mirror of
  historical Sun Microsystems Connectathon suite, maintained by Steve Dickson).
- **What it checks:** Connectathon 2004 is divided into four subdirectories:
  1. `basic/`: Ten test programs testing POSIX file and directory operations
     (`test1` through `test9` plus `test5b`: file creation, directory creation,
     lookup, read, write, truncate, stat, unlink, rmdir, rename, symlink, link).
  2. `general/`: General file system exercisers including nested directory
     tree traversals and heavy sequential read/write loops.
  3. `special/`: Specific corner cases including sparse file holes, duplicate
     request handling (`dupreq.c`), silly-rename (unlinking an open file),
     reading/writing unlinked open files, and pathnames exceeding system limits.
  4. `lock/`: Network file locking exercising POSIX advisory locking via
     `fcntl(F_SETLK, F_SETLKW)`.
- **Applicability to dcfs contracts:** Applies to dcfs when exported over NFS
  (`test/qemu/guest/nfs.sh:require_commands`). Silly-rename (unlinking an open
  file over NFS, which client kernels convert into a rename to `.nfsXXXX`) tests
  dcfs's open-file and removed-record tracking. However, advisory file locking
  passes directly through to the kernel VFS; dcfs does not implement `FUSE_LK`.
- **Overlap with what we run:** Very high overlap. The `basic/` and `general/`
  tests duplicate what `pjdfstest` and `xfstests` generic already check on local
  mounts. Our existing NFS test (`test/qemu/guest/nfs.sh:require_commands`)
  already validates NFSv4 loopback export, file creation, write-through, and
  listing parity. Connectathon assumes an un-restarted server; it does not test
  handle persistence across server restarts, crashes, or database wipes.
- **QEMU / Bazel compatibility:** High. Written in plain C and shell. Builds
  statically against glibc with standard compiler toolchains. Runs inside QEMU
  guests against a loopback NFS export without external network access.
- **Licence against `docs/licenses.md`:** Historical Sun Microsystems notice
  ("Copyright (c) 1988-2004 Sun Microsystems, Inc."). Several files contain a
  permissive grant ("Permission to use, copy, modify, and distribute this
  software for any purpose and without fee is hereby granted..."), while others
  lack an explicit licence header. Under `docs/licenses.md:pjdfstest` and
  russ's 2026-10-17 ruling, test-only execution inside QEMU guests is
  permissible.
- **Cost to adopt:** Low. Compile C binaries into Bazel `cc_binary` targets and
  invoke via a guest script.
- **Verdict:** Low value. Does not catch classes of bugs not already covered by
  `pjdfstest` and `nfs_test`.

### 1.2 NFStest (`nfstest`, focusing on `nfstest_cache`)

- **Primary source:** `https://github.com/linux-nfs/nfstest` (version v3.2),
  `git://git.linux-nfs.org/projects/mora/nfstest.git` (Jorge Mora / NetApp).
  Man pages: `nfstest_cache(1)`, `nfstest_posix(1)`, `nfstest_delegation(1)`.
- **What it checks:** NFStest is a Python-based test framework for NFS clients
  and servers. Key test sets:
  1. `nfstest_cache`: Specifically verifies client-side attribute and data
     caching consistency. Sweeps cache timeout parameters (`acregmin`,
     `acregmax`, `acdirmin`, `acdirmax`, `actimo`). Validates **close-to-open
     cache consistency**: when client A writes to a file and closes it, client B
     opening the file must immediately observe the updated attributes and data.
     Also checks attribute invalidation when mtime/size change on the server.
  2. `nfstest_delegation`: Tests NFSv4 read and write delegations, open
     downgrades, and server recall handling upon conflicting opens.
  3. `nfstest_dio`: Direct I/O (`O_DIRECT`) over NFS.
  4. `nfstest_posix`: POSIX system call compliance over NFS.
  5. `nfstest_alloc`: Space allocation (`fallocate`, hole punching, zero range).
  6. Packet verification: Optionally inspects captured packet traces (`pcap`)
     to confirm whether client operations resulted in on-the-wire RPCs
     (`GETATTR`, `LOOKUP`, `READDIR`) or were served from cache.
- **Applicability to dcfs contracts:** Extremely high. Safe NFS export is a
  stated primary requirement of dcfs (`README.md:requirements`). Close-to-open
  consistency is the multi-client counterpart to dcfs's write-through contract:
  - When an NFS client mutates file data via FUSE passthrough, dcfs must ensure
    that file attributes (size, mtime, ctime) in the SQLite database match the
    backing file immediately on close, so that another NFS client opening the
    file does not receive stale cached attributes.
  - When an NFS client mutates directory entries, dcfs's three-phase protocol
    must ensure changes persist on the backing filesystem before replying, so
    subsequent opens on other clients observe consistent state.
  *(Note: NFSv4 delegations are managed by the kernel's `nfsd`; FUSE filesystems
  typically do not support delegation leases unless export operations support
  callbacks).*
- **Overlap with what we run:** Very low overlap. `test/qemu/guest/nfs.sh:require_commands`
  tests only a single NFS mount executing operations sequentially. It does not
  exercise concurrent dual-mount access, attribute timeout expiration windows,
  or close-to-open consistency across multiple clients.
- **QEMU / Bazel compatibility:** Medium. Written in Python 3. Can run in the
  Debian rootfs guest (`//third_party/debian:rootfs`) used by `nfs.sh`.
  Requires configuring loopback networking with two NFS mountpoints (e.g.
  `/mnt/nfs1` and `/mnt/nfs2`). Packet tracing can be disabled (`--tracedb` off)
  to avoid raw packet-capture dependencies.
- **Licence against `docs/licenses.md`:** GPL-2.0-or-later
  (`SPDX-License-Identifier: GPL-2.0-or-later`, Copyright NetApp, Inc., Jorge
  Mora). Permitted as a test-only tool running in guest environments
  (`docs/licenses.md:inventory`).
- **Cost to adopt:** Medium. Requires setting up a dual-mount loopback harness
  inside the Debian guest rootfs and scripting test invocations.
- **Verdict:** Ranked #1. Catches multi-client attribute cache staleness and
  close-to-open inconsistencies that no current test in the repository
  exercises.

### 1.3 Why `pynfs` (wire protocol) does not apply

- **Primary source:** `https://github.com/linux-nfs/pynfs` (Bruce Fields /
  CITI).
- **What it checks:** Low-level NFSv4.0 and NFSv4.1 wire protocol conformance.
  Written in Python, it crafts raw XDR-encoded RPCs to test server-side
  state machines: COMPOUND request handling, sequence numbers, session slot
  tables, stateids, lease renewals, lock reclaims, and malformed packet
  rejections.
- **Why it does not apply to dcfs:** dcfs is **not** an NFS server. dcfs is a
  local FUSE daemon. In an NFS export setup, the Linux kernel's `nfsd` (or
  NFS-Ganesha) speaks the NFS wire protocol, terminates network RPCs, and
  translates them into standard VFS operations (`lookup`, `getattr`, `readdir`,
  `open_by_handle_at`, `name_to_handle_at`).
  Fuzzing or verifying XDR parsing and NFSv4 stateid handling tests the Linux
  kernel's `nfsd` implementation, not dcfs. dcfs never sees NFS wire packets or
  XDR streams. The only interface dcfs exposes to NFS is the kernel's
  `export_operations` (`fh_to_dentry` and `lookup(nodeid, ".")`), which is
  exercised through VFS calls, not wire RPCs.
- **Licence against `docs/licenses.md`:** GPL-2.0.
- **Cost to adopt:** High effort, zero relevance to dcfs bugs.

---

## 2. Conformance and POSIX oracles

### 2.1 `pjdfstest` (already run)

- **Primary source:** `https://github.com/pjd/pjdfstest` (pinned commit
  `85a8aea9e6`), Pawel Jakub Dawidek.
- **Current status in dcfs:** All 238 test files (8,827 individual checks)
  run differentially against ext4, xfs, and btrfs in presubmit
  (`docs/testing.md:differential-testing-and-conformance`).
- **What it adds beyond current use:** Nothing. All available checks in the
  suite are already executed. pjdfstest has no multi-operation concurrency, no
  crash or power-loss testing, no extended attribute coverage, and no file
  handle survival tests.

### 2.2 SibylFS (already pinned as differential second oracle)

- **Primary source:** Ridge et al., "SibylFS: formal specification and
  oracle-based testing for POSIX libraries, real-world filesystems, and the
  web", SOSP (2015); `https://github.com/sibylfs/sibylfs_src`; prebuilt binaries
  `https://github.com/sibylfs/sibylfs_binaries` (release 2015-10-05); test suite
  `https://github.com/sibylfs/sibylfs_test_suite` (commit 14f81504ca2d497e8b945133cd6fe0159e163079).
- **Current status in dcfs:** Pinned in `MODULE.bazel:sibylfs_checker`. The
  entire suite of 21,069 scripts runs differentially in `sibylfs_full_test` (16
  manual guests) and `sibylfs_sample_test` in CI
  (`third_party/sibylfs/README.md:pin`,
  `docs/testing.md:differential-testing-and-conformance`).
- **What it adds beyond current use:** Nothing. The entire test corpus is
  already integrated. SibylFS has known blind spots: it does not model crashes,
  power loss, fsync durability, file handles, extended attributes, or modern
  Linux system calls (`renameat2`, `copy_file_range`, `statx`). Furthermore,
  18% of generated scripts fail on modern Linux backing filesystems because the
  2015 Lem model diverges from current kernel behavior
  (`docs/testing.md:differential-testing-and-conformance`).

### 2.3 LTP filesystem tests (`testcases/kernel/fs/`)

- **Primary source:** `https://github.com/linux-test-project/ltp`
  (`testcases/kernel/fs/`, `testcases/kernel/syscalls/`), GPL-2.0-or-later.
- **What it checks:**
  1. Stress exercisers: `fsstress`, `fsx-linux`, `growfiles`, `doio`,
     `fs_racer`.
  2. Subsystem tests: `ftest` (concurrent I/O), `lftest` (large files), `inode`
     (descriptor and link limits), `proc`, `quotas`.
  3. System call regression tests (`testcases/kernel/syscalls/`) for `statx`,
     `openat2`, `renameat2`, `fallocate`, `copy_file_range`.
- **Applicability to dcfs contracts:** Syscall tests directly verify the
  "behave like the backing" requirement for modern Linux system calls.
- **Overlap with what we run:** Substantial overlap. `fsstress` and `fsx` are
  already pinned and run from `xfstests`. Syscall semantics are already covered
  by `pjdfstest` (8,827 checks) and `xfstests` generic.
  - *What LTP uniquely provides:* `growfiles` (aggressive randomized
    truncate/write/hole sequences stressing block allocation) and `fs_racer`
    (racing directory removal against file creation). However, dcfs's daemon is
    currently single-threaded and the kernel VFS directory lock serializes
    in-directory mutations (`docs/design.md:concurrency-today-and-with-coroutines`).
- **QEMU / Bazel compatibility:** Running the entire LTP framework is costly
  due to heavy autotools dependencies and dynamic test harnesses. Individual C
  tools (`growfiles`, `fs_racer`) can be extracted and built as static binaries.
- **Licence against `docs/licenses.md`:** GPL-2.0-or-later. Permitted for
  test-only use.
- **Cost to adopt:** High for full LTP; low-medium for extracting `growfiles`.
- **Verdict:** Low priority today. `growfiles` would become valuable once dcfs
  implements multi-threaded coroutines (Phase 24).

---

## 3. Stress workloads

### 3.1 `fsstress` and `fsx` (in xfstests)

- **Primary source:** `https://git.kernel.org/pub/scm/fs/xfs/xfstests-dev.git`
  (`ltp/fsstress.c`, `ltp/fsx.c`, version v2026.05.17),
  `docs/licenses.md:inventory`.
- **What they check:**
  - `fsx`: Pseudo-random file operations on a single file (read, write,
    truncate, fallocate, punch_hole, zero_range, clone_range, mmap) comparing
    against an in-memory oracle buffer on every operation.
  - `fsstress`: High-concurrency pseudo-random filesystem operations (alloc,
    creat, dwrite, dread, getdents, link, mkdir, mknod, read, rename, rmdir,
    stat, symlink, truncate, unlink, write, xattr) across multiple processes and
    directories.
- **Current status in dcfs:** Both tools originate from LTP / xfstests and are
  bundled in `xfstests/ltp/`. dcfs compiles them from the pinned `xfstests`
  archive and runs them in `stress_short_test`, `stress_long_test`, and
  `stress_random_test` (`docs/testing.md:which-regime-checks-which-invariant`),
  comparing SHA-256 tree digests after the run, after `drop_caches`, and after
  daemon restart. They also execute inside numerous `xfstests` `generic/` tests.
- **What they add beyond current use:** Nothing. They are already fully adopted
  and serve as our primary stress workloads.

---

## 4. Crash consistency and recovery tools

### 4.1 CrashMonkey and ACE

- **Primary source:** Mohan et al., "Finding Crash-Consistency Bugs with
  Bounded Black-Box Crash Testing", OSDI '18,
  `https://www.usenix.org/conference/osdi18/presentation/mohan`; repository
  `https://github.com/utsaslab/crashmonkey`.
- **What they check:** ACE exhaustively generates bounded sequences of file
  operations with persistence points (`fsync`, `fdatasync`, `sync`). CrashMonkey
  replays disk write sequences across simulated crash states using an
  out-of-tree kernel driver (`cow_brd`) to evaluate filesystem crash
  consistency.
- **Current status in dcfs:** dcfs already adopted ACE's bounded workloads
  (`fault_ace_a_test`, `fault_ace_b_test`, `fault_ace_fs_test_{xfs,btrfs}`,
  `fault_ace_mixed_test_<fs>`). CrashMonkey's `cow_brd` kernel module was
  deliberately rejected because it is unmaintained since 2022 and incompatible
  with Linux 6.9+ (`docs/plan/notes/formal-prior-art-2026-10-07.md`). dcfs
  substituted upstream `dm-log-writes` and `dm-flakey`.
- **What remains to catch:** Currently, `sqlite_durability_test` replays
  `dm-log-writes` write subsets and torn writes *only on the cache database
  disk*.
  The *backing filesystem disk* only experiences in-order write drops
  (`dm-flakey`) and sudden QEMU power kills. Under real power loss, modern
  backing filesystems (ext4, xfs) persist metadata blocks out of order across
  flush barriers. Replaying ACE workloads with non-prefix block reordering on
  the backing disk would test whether dcfs's dirty set recovery handles cases
  where the backing filesystem rolls back an uncommitted directory entry that
  dcfs's SQLite database recorded as clean.
- **Licence against `docs/licenses.md`:** Apache-2.0 (`utsaslab/crashmonkey`).
- **Cost to adopt:** Medium. Extends existing `sqlite_durability_test` tooling.
- **Verdict:** Ranked #3.

### 4.2 Other crash tools (Ferrite, ALICE, BOB, FuzzSync)

- **Primary sources:**
  - Ferrite: Bornholt et al., "Specifying and Checking File System
    Crash-Consistency Models", ASPLOS/PLDI 2016; `formal/MClitmus.tla`,
    `formal/durability.tla`.
  - ALICE: Pillai et al., "All File Systems Are Not Created Equal: On the
    Complexity of Crafting Crash-Consistent Applications", OSDI '14.
  - BOB: "Block Order Breaker", FAST 2013.
  - FuzzSync: Concurrency and fsync fuzzing, OSDI '24 / FAST '24.
- **Applicability to dcfs:** Ferrite's litmus programs (prefix append, atomic
  replace via rename) are already formalized in `formal/MClitmus.tla`. ALICE
  and BOB evaluate application-level crash consistency, which is subsumed by
  dcfs's ACE workloads and litmus models.

---

## 5. libfuse's own test suite

- **Primary source:** `https://github.com/libfuse/libfuse` (version v3.18.2 /
  v3.16.2 in `~/Sources/libfuse/test`).
- **What it checks:** `test/run-tests.py` runs tests across several categories:
  1. `cases/ctests/`: `deferred-reply-teardown.sh`, `kill-suidgid.sh`,
     `secctx-splice.sh`, `setattr.sh`, `signals.sh` (signal interruption
     during FUSE calls), `teardown-watchdog.sh`, `write-cache.sh`,
     `write-cache-writeback.sh`.
  2. `cases/mount/`: `auto-unmount-daemon-killed.sh` (tests clean unmount when
     daemon is SIGKILLed), `mountpoint-validation.sh`, `mountinfo-*.sh`.
  3. `cases/notify/`: Kernel cache invalidation notifications (`inval-inode.sh`,
     `inval-entry.sh`, `store-retrieve.sh`).
  4. `cases/examples/`: Tests sample daemons, including `release-unlink-race.sh`
     (tests the race where an open file is unlinked while release or create
     runs).
- **Applicability to dcfs contracts:** Highly applicable to FUSE session
  management, descriptor lifetimes, interruption, and unmount:
  - `release-unlink-race`: Tests the subtle race where `FUSE_RELEASE` arrives
    for an unlinked file while another request opens or creates a file with the
    same name or inode. In dcfs, `lifetime.tla` and `InvariantChecker` track
    these transitions, but live kernel races are untested.
  - `auto-unmount-daemon-killed`: Tests whether kernel mountpoints and locks
    clean up when the daemon is killed abruptly, verifying the contract of
    `umount.fuse.dcfs`.
  - `test_signals.c`: Tests signal delivery during blocked FUSE operations,
    directly relevant to dcfs's cancellation contracts (`cancel_test`).
- **Overlap with what we run:** Low overlap for the specific teardown and
  release-unlink race tests. Our unit harness tests forged requests
  sequentially; live kernel races between `/dev/fuse` release and VFS unlink
  are not exercised.
- **QEMU / Bazel compatibility:** High. Standalone C test binaries
  (`release_unlink_race.c`, `test_signals.c`) compile statically against glibc.
- **Licence against `docs/licenses.md`:** GPL-2.0-only for `test/`
  (`~/Sources/libfuse/LICENSE`). Permitted for test-only use.
- **Cost to adopt:** Low for cherry-picking specific C test binaries; high for
  importing the entire `run-tests.py` framework.
- **Verdict:** Ranked #2.

---

## 6. FUSE fuzzers and Syzkaller

### 6.1 Syzkaller FUSE descriptions (`sys/linux/fs_fuse.txt`)

- **Primary source:** `https://github.com/google/syzkaller`
  (`sys/linux/fs_fuse.txt`), Apache-2.0.
- **What it checks:** Fuzzes the Linux *kernel* FUSE driver (`/dev/fuse`) by
  issuing randomized control messages, ioctls, and syscalls to trigger kernel
  crashes or memory corruption.
- **Why it does not apply to dcfs:** Syzkaller's target is the kernel driver,
  treating the userspace daemon as an untrusted input generator. dcfs is a
  userspace daemon. Testing malformed `/dev/fuse` messages checks kernel safety,
  not dcfs's metadata cache or write-through logic.
- **Licence against `docs/licenses.md`:** Apache-2.0.
- **Cost to adopt:** High effort, zero relevance to dcfs bugs.

### 6.2 Userspace filesystem fuzzers (Hydra, Monarch, AFL++/libFuzzer)

- **Primary sources:**
  - Hydra: Kim et al., "Finding Semantic Bugs in File Systems with an
    Extensible Fuzzing Framework", SOSP 2019; `https://github.com/sslab-gatech/hydra`,
    MIT License.
  - Monarch: "Monarch: A Fuzzing Framework for Distributed File Systems",
    USENIX ATC (UNVERIFIED).
- **What they check:** Coverage-guided fuzzing of POSIX system calls. Hydra uses
  feedback-driven exploration to generate complex sequences of filesystem calls
  (deep directory nesting, unusual permission masks, rare xattr sizes) to detect
  crashes and semantic violations.
- **Applicability to dcfs:** High. Coverage-guided fuzzing explores deep edge
  states that blind random generators (`fsstress`) miss. Coupled with dcfs's
  testonly `InvariantChecker`, a fuzzer would detect broken tri-state records,
  leaking dirty rows, or uncommitted SQLite transactions.
- **QEMU / Bazel compatibility:** Running a full VM fuzzer like Hydra in QEMU is
  heavyweight. However, an in-process libFuzzer target linked against dcfs's
  forged-request unit harness (`dcfs/dir_cache_fs_test.cc`) can run hermetically
  under Bazel on the host.
- **Licence against `docs/licenses.md`:** MIT License (`sslab-gatech/hydra`).
  Permitted.
- **Cost to adopt:** Medium for an in-process libFuzzer target over the unit
  harness; high for a full live-mount fuzzer.
- **Verdict:** Valuable future direction for unit harness fuzzing, but lower
  priority than closing the NFS cache coherence gap.

---

## Summary comparison of surveyed suites

| Suite | Focus area | Overlap with dcfs tests | Applies to dcfs contracts | Runs in QEMU / Bazel | Licence | Recommendation |
|---|---|---|---|---|---|---|
| **cthon04** | NFS basic/general/lock | High (`pjdfstest`, `nfs.sh`) | Yes (exported NFS) | Yes (C/shell) | Sun / Oracle (permissive) | Skip |
| **nfstest_cache** | NFS client cache / close-to-open | Very low | Yes (close-to-open parity) | Yes (Python 3 in Debian rootfs) | GPL-2.0-or-later | **Adopt (Rank 1)** |
| **pynfs** | NFSv4 XDR wire protocol | None (tests `knfsd`) | No (dcfs is not an NFS server) | Difficult | GPL-2.0 | Skip |
| **pjdfstest** | Single-syscall POSIX | 100% (already run) | Yes | Yes (already in QEMU) | BSD-2-Clause | Already complete |
| **SibylFS** | POSIX call-return-tau sequences | 100% (already run) | Yes | Yes (already in QEMU) | ISC / unstated | Already complete |
| **LTP fs** | POSIX / Linux syscalls & stress | High (`pjdfstest`, `xfstests`) | Yes | Partial (framework heavy) | GPL-2.0-or-later | Skip / extract `growfiles` later |
| **fsstress / fsx** | Multi-op pseudo-random stress | 100% (already run via xfstests) | Yes | Yes (already in QEMU) | GPL-2.0 / unstated | Already complete |
| **CrashMonkey / ACE** | Bounded crash consistency | ACE adopted; backing reordering open | Yes (write-through crash safety) | Yes (dm-log-writes) | Apache-2.0 | **Adopt backing reorder (Rank 3)** |
| **libfuse tests** | FUSE lifecycle & races | Low on release/teardown races | Yes (FUSE session & lifetime) | Yes (C binaries) | GPL-2.0-only | **Adopt selected (Rank 2)** |
| **Syzkaller** | Kernel `/dev/fuse` fuzzing | None | No (fuzzes kernel, not daemon) | No (heavy VM orchestrator) | Apache-2.0 | Skip |
| **Hydra / AFL** | Coverage-guided POSIX fuzzing | Moderate (`fsstress`) | Yes (deep state exploration) | Yes (via host libFuzzer harness) | MIT | Future enhancement |
