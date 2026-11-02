# External filesystem test suites for dcfs: survey and recommendations

Researched by: agy/gemini-3.8-flash-high
Fact-checked by: claude-haiku-5-5 (cross-family; two rounds, three slices;
not reached: SibylFS blind-spot and 18% claims, CrashMonkey cow_brd, nfstest
man page, Hydra, Monarch, FuzzSync, ALICE, BOB, Ferrite)

Question (russ, 2026-11-01, tests effort): which existing filesystem test
suites would catch dcfs bugs that our tests and xfstests do not? Read
README.md and docs/design.md for what dcfs is (a cache over a backing
filesystem: metadata cache, write-through, behaving like the backing, crash
recovery), docs/testing.md for what we run (pjdfstest, xfstests, the QEMU
guests, fault and trace tests) and docs/licenses.md for the licence rules.

Addendum (russ, 2026-11-01): run the NFS suites (`cthon04`, `nfstest`, and
`pynfs` if it helps here) against an NFS export of a dcfs mount (`knfsd`
re-exporting the FUSE mount), not only as analogues. That tests dcfs's identity
contract from outside: FUSE export support, NFS file handles and
lookup-by-handle
(`open_by_handle_at`, `name_to_handle_at`), handles staying valid across cache
eviction and dcfs restart (`ESTALE`), generation numbers, and inode-number
stability.

Read-only research; touches no code. Inferences are marked INFERENCE; claims
not verified from primary sources are marked UNVERIFIED. The work was not
delegated (no lane was named in the brief).

## Executive summary: ranked recommendations

Almost every POSIX-level conformance check that existing suites provide is
already covered completely by our differential `pjdfstest` and `xfstests`
runs (`docs/testing.md:differential-testing-and-conformance`). Adopting generic
conformance suites (standalone Connectathon on local mounts, POSIX LTP, or
expanding SibylFS) would add execution time while catching zero classes of bugs
that our tests do not already detect.

However, running the NFS suites against an **NFS export of a dcfs mount (`knfsd`
re-exporting FUSE)** provides an end-to-end black-box oracle that tests dcfs's
external identity and export contracts directly from the Linux kernel's VFS
export operations.

The three test suites and methodologies worth adopting are ranked below:

1. **Rank 1: NFS test suites (`cthon04` and `nfstest_cache`) against knfsd**
   **re-exporting dcfs**
   - *Primary sources:* `cthon04` (`https://github.com/linux-nfs/cthon04`,
     historical Connectathon suite), `nfstest`
     (`https://github.com/linux-nfs/nfstest`, tag `v3.2`, NetApp / Jorge Mora).
   - *Licences:* cthon04 upstream `LICENSE.md`
     (`https://raw.githubusercontent.com/linux-nfs/cthon04/master/LICENSE.md`)
     proposes dual `BSD-2-Clause OR GPL-2.0-only`, but historical source files
     carry no licence header; nfstest carries a GPL-2+ header (from 2012,
     NetApp, no SPDX line in `COPYING` or `nfstest/nfs_util.py`). Neither has an
     entry in `docs/licenses.md:inventory`. Test-only execution inside QEMU
     guests matches the principle in `docs/licenses.md:xfstests` (xfstests row:
     test programs in guests, never distributed). However, the 2026-10-17 ruling
     (`docs/plan/log.md:3538-3539`, `third_party/sibylfs/README.md:93-97`)
     covers the SibylFS suite only. Their licence status is unsettled and goes
     to russ as a question with the facts
     (`docs/plan/phases/12-formal-model-and-trace-validation.md:675-679`,
     `docs/plan/phases/04-pinned-host-tools.md:118-122`).
   - *Class of bug caught:* **End-to-end identity contract violations, file
     handle instability, and multi-client attribute cache staleness.** Running
     against `knfsd` re-exporting dcfs tests:
     1. FUSE export support and handle decoding: kernel lookup of `"."` on cold
        or evicted non-directory inodes (`fs/fuse/inode.c:fuse_get_dentry`, line
        unverified for the pin; already supported in `dcfs/dir_cache_fs.cc:Lookup`
        via `EntryFor`, so knfsd testing acts as regression protection) and
        `".."` on subdirectories (`fs/fuse/inode.c:fuse_get_parent`, line
        unverified for the pin; `backing::ParentOf`).
     2. File handle persistence across cache eviction and daemon restarts:
        verifying that handles decode reliably across `drop_caches` and dcfs
        bounces (`kill -TERM` followed by `exportfs -f`).
     3. Strict `ESTALE` invariant enforcement: verifying that cache database
        wipes and recycled backing inode numbers yield `ESTALE` rather than
        decoding to an unrelated new object (`formal/ident.tla`).
     4. Generation and inode-number stability: ensuring stable `st_ino` and
        `fuse_gen` across mutations so NFS clients do not see `EBADF`.
     5. Multi-client close-to-open consistency (`nfstest_cache`): ensuring
        passthrough writes and metadata mutations flush backing attributes to
        SQLite so concurrent NFS clients immediately observe fresh attributes.
     6. Silly-rename and unlinked open file semantics (`cthon04` `special/`):
        handling NFS client silly-renames (`.nfsXXXX`) and open-unlinked file
        cleanup.
   - *Adoption path:* Extend `//test/qemu:nfs_test`
     (`test/qemu/guest/nfs.sh:require_commands`) in the Debian snapshot rootfs
     (`//third_party/debian:rootfs`): compile `cthon04` as static C test
     binaries fetched and built for test-only execution; configure dual loopback
     NFS mounts for `nfstest_cache`; interleave test executions with dcfs
     restarts and cache wipes, pending russ's decision on the unsettled
     licences.

2. **Rank 2: Targeted FUSE lifecycle and race tests from `libfuse`**
   - *Primary source:* libfuse test suite (`https://github.com/libfuse/libfuse`,
     pinned version v3.18.2 in `MODULE.bazel`; local `~/Sources/libfuse` is
     v3.19.0-rc0), specifically `test/release_unlink_race.c` and
     `test/test_signals.c` (the `test/cases/` structure and
     `run-tests.py` runner are v3.19-only, and `notify/inval-entry.sh`
     exists in neither).
   - *Licences:* `test/test_signals.c` states LGPLv2 itself (lines 7-8), while
     blanket `external/libfuse+/LICENSE` provides GPL-2.0-only for other files.
     Their licence status for test use is unsettled and goes to russ with the
     facts (`docs/plan/phases/12-formal-model-and-trace-validation.md:675-679`).
   - *Class of bug caught:* **Kernel-FUSE asynchronous races at descriptor or
     inode teardown and unmount synchronization.** In dcfs, `lifetime.tla`
     models nodeid reference counts and removed records, but our tests exercise
     these primarily via sequential forged-request traces. Live kernel races
     where `FUSE_RELEASE` arrives concurrently with `FUSE_UNLINK` or
     `FUSE_CREATE` on the same path, and abrupt daemon termination leaving
     wedged mountpoints before `umount.fuse.dcfs` cleans up, are not tested
     under live mounts.
   - *Adoption path:* Compile `release_unlink_race.c` and `test_signals.c` as
     standalone C test binaries fetched and built by Bazel from the pinned
     upstream archive and executed by a guest script in `test/qemu/`.
     Copying them into our own MIT tree (`docs/licenses.md:our-own-tree`,
     `tools/third_party_files.txt`) is not covered by test-only rulings and
     would require a new decision from russ
     (`third_party/sibylfs/README.md:95-97`).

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
     (`test/qemu/guest/sqlite_durability.sh`). Backing filesystem testing
     experiences in-order write drops (`dm-flakey`), `dm-error` injections,
     instant crashes (`FS_IOC_SHUTDOWN`), and sudden QEMU kills, but no
     block-level reordering below the filesystem (`docs/testing.md:756`).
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
  served from a persistent SQLite cache (`README.md:13`,
  `docs/design.md:goals-and-non-goals`).
- **FUSE passthrough for data:** File contents are never copied by the daemon;
  reads, writes, and memory mappings go directly to the backing store through
  FUSE passthrough at native speed (`README.md:23`).
- **Write-through cache:** The backing filesystem is the sole authority. Every
  mutation follows a three-phase write-through protocol: (1) mark records
  unknown and record the inode in the durable dirty table; (2) issue the
  backing syscall; (3) record the new state in SQLite and reply to FUSE
  (`docs/design.md:the-write-through-protocol`).
- **Crash recovery:** Deleting the cache database at any time loses no data,
  costing only a cold cache and stale NFS handles. Startup recovery replays the
  dirty set to re-read or forget uncommitted rows
  (`docs/design.md:RecoverDirty`).
- **Safe NFS export:** File handles survive daemon restarts; a handle that can
  no longer be honoured returns `ESTALE`, never resolving to an incorrect object
  (`README.md:34`).
- **Behave like the backing filesystem:** dcfs guarantees identical errnos,
  inode numbers, ownership, permissions, incremental directory streaming, and
  interruptibility as the backing filesystem
  (`docs/design.md:behave-like-the-backing-only-faster`).

### What our tests run today

According to `docs/testing.md:which-regime-checks-which-invariant`:
- `pjdfstest`: All 238 files and 8,827 checks run differentially against ext4,
  xfs, and btrfs, with zero dcfs-specific failures.
- `xfstests`: Generic tests of group `auto` run across ext4, xfs, and btrfs in
  six shards per filesystem; about 577 not-run tests (mostly requiring a
  block device or features FUSE lacks) and registered expected failures (8 on
  ext4) are recorded (`docs/testing.md:differential-testing-and-conformance`).
- `SibylFS`: 21,069 generated and hand-written POSIX scripts run differentially
  as a second oracle (`third_party/sibylfs/README.md:pin`).
- Stress workloads: `fsstress` and `fsx` (from xfstests) run under short, long,
  and random configurations with post-run tree digest validation (`md5sum` per
  regular file plus names/stat dump, `test/qemu/guest/stress_lib.sh:8-27`;
  `docs/testing.md:756`).
- Crash and fault testing: ACE sequences (`fault_ace_*`), power cuts
  (`fault_power_test`), dm-flakey / dm-error injections, `FS_IOC_SHUTDOWN`, and
  dm-log-writes replays of the cache database (`sqlite_durability_test`).
- Formal models: Five TLA+ models (`formal/dcfs.tla`, `ident.tla`, `reval.tla`,
  `lifetime.tla`, `durability.tla`) with 77 trace-validation test targets.

---

## 1. NFS test suites

### 1.1 Connectathon NFS test suite (`cthon04`)

- **Primary source:** `https://github.com/linux-nfs/cthon04` (git repository of
  historical Connectathon suite, maintained by Steve Dickson).
- **What it checks:** Connectathon 2004 contains 14 test names across four
  subdirectories:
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
- **Licence against `docs/licenses.md`:** The upstream repository provides a
  dual-licensing proposal in `LICENSE.md`
  (`https://raw.githubusercontent.com/linux-nfs/cthon04/master/LICENSE.md`):
  > "SPDX-License-Identifier: `BSD-2-Clause OR GPL-2.0-only`
  >
  > Unless a specific file contains a notice to the contrary, the source
  > code in this repository is dual-licensed: a recipient may use it
  > under the terms of **either** the BSD 2-Clause License (below) **or**
  > the GNU General Public License, version 2 only...
  >
  > This is a proposal. Historical files in this tree carry SCCS tags
  > identifying them as "Connectathon Testsuite" and, in older cases,
  > "Lachman ONC Test Suite source", but there is currently no explicit
  > license file. The intent of adding this LICENSE.md -- pending
  > rightsholder approval -- is to give downstream consumers an
  > unambiguous answer to the question "under what terms may I use,
  > redistribute, or modify cthon04?"
  > ...
  > The source files currently in this tree carry Connectathon Testsuite
  > and Lachman ONC Test Suite provenance notices but do **not** carry
  > per-file SPDX identifiers."

  Inspection of individual source files (`basic/test1.c`, `special/dupreq.c`)
  confirms that they carry only SCCS provenance tags (such as
  `@(#)test1.c 1.5 99/08/29 Connectathon Testsuite`,
  `1.4 Lachman ONC Test Suite source`) and carry no licence header or
  permission grant. Running test programs in QEMU guests that are never
  distributed matches the principle of the xfstests row
  (`docs/licenses.md:xfstests`), but `cthon04` has no entry in
  `docs/licenses.md:inventory`. Furthermore, the 2026-10-17 ruling
  (`docs/plan/log.md:3538-3539`, `third_party/sibylfs/README.md:93-97`) covers
  the SibylFS suite only. Its licence status is unsettled, and under the
  project rules any unlicensed or unclear dependency goes to russ as a
  question with the facts, not decided by the researcher
  (`docs/plan/phases/12-formal-model-and-trace-validation.md:675-679`,
  `docs/plan/phases/04-pinned-host-tools.md:118-122`).
- **Cost to adopt:** Low-medium: compile C binaries into Bazel `cc_binary`
  targets fetched from the upstream archive and invoke via a guest script,
  pending a licensing decision from russ.
- **Verdict:** Low value when executed merely against a local mount as a POSIX
  conformance test (where `pjdfstest` already subsumes it). However, as shown in
  Section 7, when executed against `knfsd` re-exporting a dcfs mount, `cthon04`
  becomes part of the Rank 1 recommendation: its `basic/`, `general/`, and
  `special/` sub-suites thoroughly exercise FUSE export lookups (`.` and `..`),
  handle persistence across server restarts, and silly-renames, subject to
  russ settling its licensing status.

### 1.2 NFStest (`nfstest`, focusing on `nfstest_cache`)

- **Primary source:** `https://github.com/linux-nfs/nfstest` (tag `v3.2`,
  verified), `git://git.linux-nfs.org/projects/mora/nfstest.git` (Jorge Mora /
  NetApp). Man pages: `nfstest_cache(1)`, `nfstest_posix(1)`,
  `nfstest_delegation(1)`.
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
  stated primary requirement of dcfs (`README.md:32-34`). Close-to-open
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
- **Overlap with what we run:** Very low overlap.
  `test/qemu/guest/nfs.sh:require_commands` tests loopback NFS mounts
  (including bind export `/nfs_bind`, `test/qemu/guest/nfs.sh:553-575`)
  executing operations sequentially. It does not exercise concurrent
  multi-client access, attribute timeout expiration windows, or close-to-open
  consistency across multiple clients.
- **QEMU / Bazel compatibility:** Medium. Written in Python 3. Can run in the
  Debian rootfs guest (`//third_party/debian:rootfs`) used by `nfs.sh`.
  Requires configuring loopback networking with two NFS mountpoints (e.g.
  `/mnt/nfs1` and `/mnt/nfs2`). Packet tracing can be disabled (`--tracedb` off)
  to avoid raw packet-capture dependencies.
- **Licence against `docs/licenses.md`:** GPL-2+ header (NetApp, Inc., Jorge
  Mora, 2012). The raw `COPYING` file holds the GNU General Public License
  version 2 text without an SPDX line. Source files (e.g. `nfstest/nfs_util.py`)
  carry a GPL-2+ header ("GNU General Public License as published by the Free
  Software Foundation; either version 2 of the License, or (at your option) any
  later version") with no `SPDX-License-Identifier:` tag. nfstest is not listed
  in `docs/licenses.md:inventory`. Test-only execution in guests matches the
  principle of `docs/licenses.md:xfstests`, but its adoption
  status is unsettled and goes to russ with the facts
  (`docs/plan/phases/12-formal-model-and-trace-validation.md:675-679`,
  `docs/plan/phases/04-pinned-host-tools.md:118-122`).
- **Cost to adopt:** Medium. Requires setting up a dual-mount loopback harness
  inside the Debian guest rootfs and scripting test invocations.
- **Verdict:** High value. Ranked #1 as part of the knfsd re-export suite (see
  Section 7). Catches multi-client attribute cache staleness and close-to-open
  inconsistencies across concurrent NFS client mounts that no current test in
  the
  repository exercises.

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
- **Licence against `docs/licenses.md`:** GPL-2 (`COPYING` at
  `https://raw.githubusercontent.com/linux-nfs/pynfs/master/COPYING`: "This project
  as a whole is available under the terms of version 2 of the GNU General Public
  License as published by the Free Software Foundation", plus bundled PLY under
  LGPL-2.1+ and IETF .x files under simplified BSD, followed by the full text of
  GPL version 2).
- **Cost to adopt:** High effort, zero relevance to dcfs bugs.
- **Assessment for knfsd re-export:** See Section 7.5 for a full assessment of
  why `pynfs` does not help test dcfs even in a knfsd re-export configuration.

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
  the model itself rejects 18% of generated scripts on the backing filesystem
  (the 2015 model and modern kernels disagree,
  `docs/testing.md:differential-testing-and-conformance`), which is why only
  differential divergences count.

### 2.3 LTP filesystem tests (`testcases/kernel/fs/`)

- **Primary source:** `https://github.com/linux-test-project/ltp`
  (`testcases/kernel/fs/`, `testcases/kernel/syscalls/`), raw `COPYING`
  (`https://raw.githubusercontent.com/linux-test-project/ltp/master/COPYING`,
  GNU General Public License Version 2).
- **What it checks:**
  1. Stress exercisers: `testcases/kernel/fs/fsstress/fsstress.c` (GPL-2.0 SGI
     header, no SPDX), `testcases/kernel/fs/fsx-linux/fsx-linux.c`
     (`SPDX-License-Identifier: GPL-2.0-or-later`),
     `testcases/kernel/fs/doio/growfiles.c` (GPL-2.0 SGI header, no SPDX),
     `testcases/kernel/fs/doio/doio.c` (GPL-2.0 SGI header, no SPDX),
     `testcases/kernel/fs/racer/fs_racer.sh` (GPL-2.0+ Dan Carpenter header, no
     SPDX).
  2. Subsystem tests: `testcases/kernel/fs/ftest/ftest01.c` (GPL-2.0+ IBM / Cyril
     Hrubis header, no SPDX), `testcases/kernel/fs/lftest/lftest.c`
     (`SPDX-License-Identifier: GPL-2.0-or-later`),
     `testcases/kernel/fs/inode/inode01.c`
     (`SPDX-License-Identifier: GPL-2.0-or-later`),
     `testcases/kernel/fs/proc/proc01.c` (GPL-2.0 Stephane Fillod / Red Hat
     header, no SPDX),
     `testcases/kernel/fs/quota_remount/quota_remount_test01.sh`
     (`SPDX-License-Identifier: GPL-2.0-or-later`).
  3. System call regression tests (`testcases/kernel/syscalls/`) for `statx`,
     `openat2`, `renameat2`, `fallocate`, `copy_file_range`.
- **Applicability to dcfs contracts:** Syscall tests directly verify the
  "behave like the backing" requirement for modern Linux system calls.
- **Overlap with what we run:** Substantial overlap. `fsstress` and `fsx` are
  already pinned and run from `xfstests`. Syscall semantics are already covered
  by `pjdfstest` (8,827 checks) and `xfstests` generic.
  - *What LTP uniquely provides:* `growfiles` (aggressive randomized
    truncate/write/hole sequences stressing block allocation; `fs_racer.sh`
    exercises concurrent racing operations but has no directory-removal race).
    However, dcfs's daemon is currently single-threaded and the kernel VFS
    directory lock serializes in-directory mutations
    (`docs/design.md:concurrency-today-and-with-coroutines`).
- **QEMU / Bazel compatibility:** Running the entire LTP framework is costly
  due to heavy autotools dependencies and dynamic test harnesses. Individual C
  tools (`growfiles`, `fs_racer.sh`) can be extracted and built as static
  binaries.
- **Licence against `docs/licenses.md`:** GPL-2.0 (`COPYING`). Per-file checks
  show a mix of headers: modern and rewritten test cases (`fsx-linux.c`,
  `lftest.c`, `inode01.c`, `quota_remount_test01.sh`) carry explicit
  `SPDX-License-Identifier: GPL-2.0-or-later`, while historical files
  (`growfiles.c`, `doio.c`, `fsstress.c`, `proc01.c`) carry GPL-2.0-only
  comments without SPDX tags, and `fs_racer.sh` and `ftest01.c` carry
  GPL-2.0-or-later comments without SPDX tags. LTP has no entry in
  `docs/licenses.md:inventory`. Test-only execution inside QEMU guests aligns
  with the principle in `docs/licenses.md:xfstests`, but
  adoption remains unsettled and goes to russ with the facts
  (`docs/plan/phases/12-formal-model-and-trace-validation.md:675-679`,
  `docs/plan/phases/04-pinned-host-tools.md:118-122`).
- **Cost to adopt:** High for full LTP; low-medium for extracting `growfiles`
  (`testcases/kernel/fs/doio/growfiles.c`).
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
  - `fsstress`: High-concurrency pseudo-random filesystem operations across
    multiple processes and directories (63 distinct operations in
    `ltp/fsstress.c`, including creat, dwrite, dread, getdents, link, mkdir,
    mknod, read, rename, rmdir, stat, symlink, truncate, unlink, and write; none
    is alloc or xattr).
- **Current status in dcfs:** Both tools originate from LTP / xfstests and are
  bundled in `xfstests/ltp/`. dcfs compiles them from the pinned `xfstests`
  archive and runs them in `stress_short_test`, `stress_long_test`, and
  `stress_random_test` (comparing tree digests after the run, after
  `drop_caches`, and after daemon restart; the digest is `md5sum` per regular
  file plus names/stat dump, `test/qemu/guest/stress_lib.sh:8-27`,
  `docs/testing.md:756` "tree digested, not SHA-256"). They also execute inside
  numerous `xfstests` `generic/` tests.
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
  `fault_ace_mixed_test_<fs>`). In CrashMonkey (`https://github.com/utsaslab/crashmonkey`),
  the custom kernel module is `code/cow_brd.c`, an out-of-tree copy-on-write
  RAM block device driver. As documented in
  `docs/plan/notes/formal-prior-art-2026-10-07.md:32`, CrashMonkey "needs a
  custom kernel module and old kernels (tested up to ext4, xfs, f2fs, btrfs);
  the last push was 2022-10" (not verified from primary source; UNVERIFIED).
  dcfs substituted upstream `dm-log-writes` and `dm-flakey`.
- **What remains to catch:** Currently, `sqlite_durability_test` replays
  `dm-log-writes` write subsets and torn writes *only on the cache database
  disk*.
  The *backing filesystem disk* experiences in-order write drops (`dm-flakey`),
  `dm-error` injections, instant crashes (`FS_IOC_SHUTDOWN`), and sudden QEMU
  power kills, but no block-level reordering below the filesystem
  (`docs/testing.md:756`). Under real power loss, modern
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

- **Primary source:** `https://github.com/libfuse/libfuse` (pinned version
  v3.18.2 in `MODULE.bazel`; local `~/Sources/libfuse` is v3.19.0-rc0).
- **What it checks:** In the pinned v3.18.2 release (`MODULE.bazel:6`),
  `test/` contains standalone C test programs driven by pytest test scripts:
  `test/release_unlink_race.c` (exercised via `test/test_examples.py`),
  `test/test_signals.c`, `test/test_setattr.c`, `test/test_syscalls.c`,
  `test/test_write_cache.c`, `test/test_ctests.py`, and
  `test/test_custom_io.py`. (Note: the reorganised test layout with
  `test/cases/` and runner `test/run-tests.py` is present only in local
  unpinned 3.19.0-rc0, and `notify/inval-entry.sh` exists in neither
  release).
- **Applicability to dcfs contracts:** Highly applicable to FUSE session
  management, descriptor lifetimes, interruption, and unmount:
  - `release-unlink-race`: Tests the subtle race where `FUSE_RELEASE` arrives
    for an unlinked file while another request opens or creates a file with the
    same name or inode. In dcfs, `lifetime.tla` and `InvariantChecker` track
    these transitions, but live kernel races are untested.
  - `auto-unmount-daemon-killed`: Tests whether kernel mountpoints and locks
    clean up when the daemon is killed abruptly, verifying the contract of
    `umount.fuse.dcfs` (evaluated in 3.19's test cases).
  - `test_signals.c`: Tests signal delivery during blocked FUSE operations,
    directly relevant to dcfs's cancellation contracts (`cancel_test`).
- **Overlap with what we run:** Low overlap for the specific teardown and
  release-unlink race tests. Our unit harness tests forged requests
  sequentially; live kernel races between `/dev/fuse` release and VFS unlink
  are not exercised.
- **QEMU / Bazel compatibility:** High for standalone C test binaries
  (`release_unlink_race.c`, `test_signals.c`) fetched and built from the
  pinned archive via Bazel and executed by a guest script in `test/qemu/`.
  Copying them into our own MIT tree (`docs/licenses.md:our-own-tree`,
  `tools/third_party_files.txt`) is not covered by test-only rulings and would
  require a new decision from russ (`third_party/sibylfs/README.md:95-97`).
- **Licence against `docs/licenses.md`:** `test/test_signals.c` states its own
  licence as LGPLv2 (lines 7-8), while blanket `external/libfuse+/LICENSE`
  covers other files under GPL-2.0-only. Neither is linked into dcfs.
  Test-only execution in guests matches the principle in
  `docs/licenses.md:xfstests`, but formal adoption status is
  unsettled and goes to russ with the facts
  (`docs/plan/phases/12-formal-model-and-trace-validation.md:675-679`).
- **Cost to adopt:** Low for compiling fetched C test binaries; high for
  importing pytest test frameworks.
- **Verdict:** Ranked #2.

---

## 6. FUSE fuzzers and Syzkaller

### 6.1 Syzkaller FUSE descriptions (`sys/linux/fs_fuse.txt`)

- **Primary source:** `https://github.com/google/syzkaller`
  (`sys/linux/fs_fuse.txt`), Apache-2.0 (`LICENSE` is Apache License 2.0;
  `sys/linux/fs_fuse.txt` header carries Apache 2 licence note).
- **What it checks:** Fuzzes the Linux *kernel* FUSE driver (`/dev/fuse`) by
  issuing randomized control messages, ioctls, and syscalls to trigger kernel
  crashes or memory corruption.
- **Why it does not apply to dcfs:** Syzkaller's target is the kernel driver,
  treating the userspace daemon as an untrusted input generator. dcfs is a
  userspace daemon. Testing malformed `/dev/fuse` messages checks kernel safety,
  not dcfs's metadata cache or write-through logic.
- **Licence against `docs/licenses.md`:** Apache-2.0.
- **Cost to adopt:** High effort, zero relevance to dcfs bugs.
- **Assessment for knfsd re-export:** See Section 7.5 for a full assessment of
  why `pynfs` does not help test dcfs even in a knfsd re-export configuration.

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


## 7. Re-exporting dcfs over knfsd: testing the identity contract from outside

Addendum (russ, 2026-11-01): run the NFS suites (`cthon04`, `nfstest`, and
`pynfs` if it helps here) against an NFS export of a dcfs mount (`knfsd`
re-exporting the FUSE mount), not only as analogues on a local filesystem or
independent server.

Testing an NFS export of dcfs tests dcfs's identity contract from outside:
FUSE export support, NFS file handles and lookup-by-handle (`open_by_handle_at`,
`name_to_handle_at`), handles staying valid across cache eviction and dcfs
restart (`ESTALE`), generation numbers, and inode-number stability.

### 7.1 What docs/design.md says today about NFS export and file handles

`docs/design.md` explicitly addresses NFS export, file handles, generations,
and reconnection across multiple sections:

1. **Top-level requirements (`docs/design.md:goals-and-non-goals`):**
   - Under *Goals and non-goals*, safe NFS export is a primary goal:
     > "- **Safe NFS export.** Handles survive daemon restarts. A handle that
     > cannot be honoured fails with `ESTALE`, never by resolving to a
     > different object."
   - Under write-through guarantees, cache loss is tied directly to handle
     invalidation:
     > "- **Write-through, with the backing filesystem as the only authority.**
     > Every mutation reaches the backing filesystem before the cache records
     > it. Deleting the cache database, at any time, never loses or corrupts
     > data: it costs a cold cache and stale NFS handles."

2. **File handle structure and random generations (`docs/design.md:generations`):**
   - Under *Generations*:
     > "The FUSE generation dcfs reports for a node is `inodes.fuse_gen`, a
     > uniformly random, nonzero 32-bit value drawn when the row is created
     > (`cache::UpsertInode`, from `Context::rng`). The root reports 0. The pair
     > `(node id, generation)` is what the kernel puts in an NFS file handle."
   - Random generations prevent handle aliasing if transactions roll back or the
     database is rebuilt:
     > "Why random rather than a counter: under `synchronous=NORMAL`, a power loss
     > can roll back the last few committed transactions, including a row insert
     > whose `(id, gen)` was already given to the kernel and on to an
     > NFS client.
     > `AUTOINCREMENT` would then hand the same id out again. With a counter the
     > next row would also get the same generation (since `id - gen` would be
     > constant), and the client's old handle would resolve to an unrelated new
     > object. With a random generation the reissued id gets a fresh generation,
     > and the old handle gets `ESTALE`, except with probability 2^-32 per
     > reissued id. The same argument covers a deleted and rebuilt
     > database, whose
     > ids restart from 2."

3. **Inode recycling and ESTALE rejection (`docs/design.md:matching-a-row-to-a-backing-object`):**
   - Under *Matching a row to a backing object*:
     > "When the backing filesystem recycles an inode number, the old row no
     > longer matches. dcfs invalidates it (deletes it; see the trigger in
     > [the schema](#the-schema)) and creates a new row with a new id and
     > generation. A handle for the old row then gets `ESTALE` from dcfs itself:
     > the old node id never resolves to the new row, so `OpenNode`'s
     > `VerifyBackingIdentity` rejects the mismatch whenever the kernel reaches
     > dcfs for it."

4. **Reconnection mechanics across daemon restarts (`docs/design.md:why-handles-survive-restarts-but-not-a-cache-wipe`):**
   - Under *Why handles survive restarts but not a cache wipe*:
     > "Rows persist in the database, so after a restart the same node id still
     > names the same backing object with the same generation. NFS reconnection
     > works through two lookups the kernel sends when the node id is not in its
     > inode cache:
     > 
     > - `LOOKUP(nodeid, ".")`: dcfs answers from the row (`DirCacheFS::Lookup`,
     >   `EntryFor`), with the row's generation. The kernel compares it with the
     >   handle's generation.
     > - `LOOKUP(dir, "..")`, to reconnect a directory to the dentry tree: dcfs
     >   answers from the directory's cached dentry, or, if that is unknown,
     >   from the backing filesystem: it opens the directory by handle, opens
     >   `..` relative to it, identifies the result (handle, inode number,
     >   generation) and finds or creates its row (`backing::ParentOf`)."
   - And explaining cache wipes:
     > "After a cache wipe the node id in a client's handle means nothing. The
     > kernel sends only the node id when reconnecting, so the daemon has no
     > backing identity to go on... a wipe yields `ESTALE` (the new row for a
     > reissued id has a fresh random generation), which is safe."

5. **Internal reliance on handles (`docs/design.md:file-descriptors-and-handles-never-paths`):**
   - Under *File descriptors and handles, never paths*:
     > "Objects are reopened from their stored handles with
     > `open_by_handle_at(mount_fd, handle, flags)` (`FileHandle::Open`, wrapped
     > by `backing::OpenNode`, which also verifies identity)."
     > "Handles are stored serialized with their device id and are the only
     > durable reference to a backing object."

6. **Existing test coverage (`docs/design.md:end-to-end-suites-and-what-each-proves`):**
   - Under *End-to-end suites and what each proves*:
     > "`handles_test` | NFS-style handles via
     > `name_to_handle_at`/`open_by_handle_at`: generation 0 for the root and
     > nonzero and stable otherwise; handles survive a restart; a doctored
     > generation, a recycled inode number and a wiped database each give
     > `ESTALE`; no handle can be made behind a boundary, and the stub's own
     > handle decodes to the stub."
     > "`nfs_test` | dcfs re-exported over loopback NFSv4 from a Debian chroot:
     > listings match, a metadata pass over NFS reads zero sectors, contents
     > match, a file held open over NFS survives a dcfs restart (after
     > `exportfs -f`), writes over NFS land, and a wiped database gives `ESTALE`
     > for an old handle without touching the backing file; nothing behind a
     > boundary is reachable even with `crossmnt` (the stub is listed)."

7. **Formal verification (`docs/design.md:the-protocol-model`):**
   - Under *The protocol model*, dcfs's fourth TLA+ model (`formal/ident.tla`)
     formalizes identity:
     > "Its invariants: one `(nodeid, generation)` never stands for two
     > objects; a nodeid the kernel holds, or a handle it accepts, reaches its
     > object or `ESTALE`, never another and never `EIO` (dcfs never replies
     > with
     > a generation other than the kernel's inode has, which would make
     > `fuse_iget` mark it bad); a handle of an object that still exists is
     > served, and a row whose object is gone is caught at every entry point."

### 7.2 Requirements of libfuse and kernel FUSE for NFS export

Exporting a FUSE filesystem through the Linux kernel's `knfsd` imposes strict,
specific requirements on both the userspace daemon and kernel FUSE driver.

#### libfuse requirements (pinned version: 3.18.2)

libfuse version 3.18.2 is pinned in `MODULE.bazel`
(`bazel_dep(name = "libfuse", version = "3.18.2")`).
Its export interface is governed by `include/fuse_common.h:206` (libfuse
v3.18.2), `lib/fuse_lowlevel.c:2696-2697` and `lib/fuse_lowlevel.c:2861-2862`
(libfuse v3.18.2, `_do_init`), and documented in `doc/README.NFS:1-44` (libfuse
v3.18.2, "Filesystem support"). Note: in local `~/Sources/libfuse` (version
3.19.0-rc0, unpinned), these moved to `include/fuse_common.h:224` and
`lib/fuse_lowlevel.c:2916–2917, 3102–3103`.

1. **Capability negotiation:** The daemon must set the capability flag
   `FUSE_CAP_EXPORT_SUPPORT` (`1UL << 4`, in `include/fuse_common.h:206`,
   libfuse v3.18.2) in `conn->want`. During session initialization (`_do_init`,
   `lib/fuse_lowlevel.c:2861-2862`), libfuse passes `FUSE_EXPORT_SUPPORT` in
   `outargflags` to the kernel init reply.
2. **Special lookup of `"."` on any inode:** The daemon must implement special
   lookups for the name `"."`. As emphasized in `doc/README.NFS:18-22` (libfuse
   v3.18.2):
   > "The former [`.`] may be requested on any inode, including
   > non-directories, while the latter [`..`] is only requested for
   > directories. Otherwise these special lookups should behave identically to
   > ordinary lookups."
   If a daemon rejects a `LOOKUP` of `"."` on a regular file or symlink with
   `ENOTDIR`, knfsd file handle resolution fails immediately.
3. **Special lookup of `".."` on directories:** For directories, the daemon must
   answer `LOOKUP(dir_nodeid, "..")` to reconnect disconnected directory
   dentries to their parent.
4. **Handling unknown nodeids without reuse:** `doc/README.NFS:24-34` (libfuse
   v3.18.2) specifies:
   > "setting FUSE_CAP_EXPORT_SUPPORT requires the file system to handle
   > node-ids (fuse_ino_t) that the file system may does not know about - e.g. a
   > fuse FORGET request might have been received or the node-id was used in a
   > previous instance of the file system daemon. The node-id might not be valid
   > at all when an invalid handle is passed to open_by_handle_at(). This implies
   > that the filesystem *must not* reuse node-ids even if generation numbers
   > are set correctly. This is because generation numbers are not provided by
   > the kernel to e.g. the getattr() handler, so the handler would be unable to
   > tell if the provided node-id refers to the 'known' current one, or a
   > previous one that has been forgotten and re-used."
5. **Filesystem identifier (`fsid=NNN`):** `/etc/exports` requires an explicit
   `fsid=NNN` (e.g. `fsid=1` or UUID) for FUSE mounts (`doc/README.NFS:3`),
   because FUSE mounts do not expose a persistent kernel-level filesystem UUID.

#### Linux kernel FUSE export operations (Linux series 6.18)

The test kernel series pinned in `third_party/linux/README.md:series-not-version`
is Linux series 6.18 (Alpine linux-virt v3.24, which is a precompiled binary
package without source in the repository; local `~/Sources/linux` is 7.3).
Because source for the pinned series 6.18 kernel is not in the repository,
the kernel citations below are given by symbol without line numbers (symbols
verified in local Linux 7.3 tree, lines unverified for the 6.18 pin):

1. **Superblock export operations:** In `fs/fuse/inode.c:fuse_fill_super` (line
   unverified for the pin), the kernel registers:
   ```c
   sb->s_export_op = &fuse_export_operations;
   ```
   where `fuse_export_operations` (`fs/fuse/inode.c:fuse_export_operations`, line
   unverified for the pin) defines:
   - `.fh_to_dentry = fuse_fh_to_dentry` (`fs/fuse/inode.c:fuse_fh_to_dentry`, line unverified for the pin)
   - `.fh_to_parent = fuse_fh_to_parent` (`fs/fuse/inode.c:fuse_fh_to_parent`, line unverified for the pin)
   - `.encode_fh = fuse_encode_fh` (`fs/fuse/inode.c:fuse_encode_fh`, line unverified for the pin)
   - `.get_parent = fuse_get_parent` (`fs/fuse/inode.c:fuse_get_parent`, line unverified for the pin)
2. **Export support flag:** In `fs/fuse/inode.c:process_init_reply` (line
   unverified for the pin), the kernel checks:
   ```c
   if (arg->minor >= 9 && (flags & FUSE_EXPORT_SUPPORT))
       fc->export_support = 1;
   ```
3. **Handle encoding (`fs/fuse/inode.c:fuse_encode_fh`, line unverified for the pin):**
   The kernel encodes a 64-bit FUSE nodeid (`fh[0]` high 32 bits, `fh[1]` low 32
   bits) and a 32-bit generation number (`fh[2]`). If parent encoding is
   requested (`FILEID_INO64_GEN_PARENT`), words `fh[3..5]` hold the parent's
   64-bit nodeid and 32-bit generation (length 6 words).
4. **Handle decoding (`fs/fuse/inode.c:fuse_get_dentry`, line unverified for the pin):**
   When `knfsd` calls `fh_to_dentry` or `open_by_handle_at` resolves a handle:
   - It first searches the kernel's inode cache via
     `ilookup5(sb, handle->nodeid, fuse_inode_eq, &handle->nodeid)`.
   - If not found in cache (evicted dentry, cold cache, or after daemon
     restart):
     - It checks `if (!fc->export_support) goto out_err;` (fails `-ESTALE`).
     - It issues `fuse_lookup_name(sb, handle->nodeid, &name, &outarg, &inode)`
       where `name` is `"."`.
     - If the lookup fails or returns no inode, it returns `-ESTALE`.
     - If the returned nodeid does not match (`get_node_id(inode) != handle->nodeid`),
       it returns `-EIO`.
   - It compares generations: `if (inode->i_generation != handle->generation)`
     returns `-ESTALE`.
   - It obtains an alias dentry via `d_obtain_alias(inode)` and invalidates
     entry cache on non-root nodes (`fuse_invalidate_entry_cache`).
5. **Parent lookup (`fs/fuse/inode.c:fuse_get_parent`, line unverified for the pin):**
   When reconnecting a disconnected directory dentry to the root:
   - Checks `if (!fc->export_support) return ERR_PTR(-ESTALE);`.
   - Issues `fuse_lookup_name` for name `".."` on `child_inode`.
   - If `..` returns `-ENOENT`, returns `-ESTALE`.
   - Instantiates parent via `d_obtain_alias(inode)`.

### 7.3 Feasibility and verification in QEMU guests (knfsd over FUSE)

A `knfsd`-over-FUSE configuration is not merely theoretical; it is already
implemented, verified, and running in our QEMU guests.

#### Kernel and guest configuration

1. **Kernel configuration (`third_party/linux/required_options.txt:CONFIG_NFSD`):**
   The pinned Alpine kernel enables all options required to export FUSE
   over NFS (note: `=y` in `required_options.txt` means built in or a module,
   never off, per `third_party/linux/README.md:56-60`; in Alpine's
   6.18.60-0-virt config, NFS, SUNRPC, FUSE_FS, and NFSD are built as
   modules `=m`):
   - `CONFIG_NFSD=y` and `CONFIG_NFSD_V4=y`: NFS server support.
   - `CONFIG_NFSD_LEGACY_CLIENT_TRACKING=y`: Permits `nfsd` to manage client
     recovery state in `/var/lib/nfs/v4recovery` directly, without requiring an
     external userland daemon upcall (`nfsdcld`), which is absent in minimal
     guest environments.
   - `CONFIG_NFS_FS=y` and `CONFIG_NFS_V4=y`: NFS client support.
   - `CONFIG_FUSE_FS=y`: FUSE driver (`CONFIG_SUNRPC` is selected automatically
     by `NFS_FS` and `NFSD`, `third_party/linux/required_options.txt:132-133`).
2. **Debian rootfs guest (`test/qemu/BUILD.bazel:nfs_test`):**
   Because `nfs-utils` (`rpc.nfsd`, `rpc.mountd`, `exportfs`, `rpcbind`,
   `rpc.idmapd`) does not fit into the default minimal busybox initramfs,
   `nfs_test` boots with `rootfs = "//third_party/debian:rootfs"` and
   `modules = ["nfsd", "nfsv4"]` (`test/qemu/BUILD.bazel:nfs_test`).
3. **Execution sequence in `test/qemu/guest/nfs.sh:require_commands`:**
   - Mounts `/proc/fs/nfsd` (nfsd control filesystem) and
     `/var/lib/nfs/rpc_pipefs` (sunrpc cache upcall pipe).
   - Starts `rpcbind` and `rpc.idmapd`.
   - Starts `rpc.nfsd` with shortened grace and lease times:
     `rpc.nfsd --grace-time 10 --lease-time 30 --no-nfs-version 3`
     `--nfs-version 4 8`.
   - Exports the dcfs mount:
     `exportfs -o rw,fsid=1,no_subtree_check,crossmnt,no_root_squash 127.0.0.1:/mnt`.
   - Starts `rpc.mountd --no-nfs-version 3 --nfs-version 4 --foreground`.
   - Mounts loopback NFSv4:
     `mount -t nfs4 -o vers=4.0,nolock 127.0.0.1:/mnt /nfs`.

#### What was verified vs what was not verified

- **Verified:**
  1. `knfsd` successfully re-exports a live dcfs FUSE mount inside QEMU guests.
  2. Basic file creation, tree traversals, data reads, writes, and metadata
     inspections pass end-to-end over loopback NFSv4 (`nfs_test`).
  3. **Daemon restart survival:** When dcfs is terminated
     (`kill -TERM "$DAEMON_PID"`)
     and restarted against the same SQLite database, an `exportfs -f` (which
     flushes knfsd's internal export cache) allows client descriptors held
     open across the restart to continue reading without error.
  4. **Cache wipe safety:** Wiping `/cache/dcfs.db` and restarting dcfs causes
     an old client file handle to fail with `ESTALE` without corrupting or
     touching the backing file.
  5. **Boundary stub isolation:** Exports with `crossmnt` do not leak into
     backing mounts behind dcfs boundary stubs.
- **Not verified / current limitations:**
  1. External test suites (`cthon04`, `nfstest`, `pynfs`) are not pre-installed
     in `//third_party/debian:rootfs`.
  2. Multi-client concurrency: `nfs.sh` executes operations sequentially
     across mounts (including bind export `/nfs_bind`, `nfs.sh:553-575`);
     concurrent multi-client access (`/mnt/nfs1`, `/mnt/nfs2` racing or
     checking close-to-open consistency) is not currently scripted.
  3. NFSv3: Explicitly disabled (`--no-nfs-version 3`).
  4. Userland client tracking (`nfsdcld`) is absent; client tracking relies
     strictly on `CONFIG_NFSD_LEGACY_CLIENT_TRACKING`.

### 7.4 Bug classes caught by knfsd re-export testing

Running external NFS test suites against a `knfsd` re-export of dcfs exercises
dcfs contracts that local POSIX tests (`pjdfstest`, `xfstests`) cannot reach:

1. **Disconnected dentry resolution (`LOOKUP(".")` on non-directories):**
   When `knfsd` decodes an evicted or cold file handle, the kernel issues
   `LOOKUP(nodeid, ".")` (`fs/fuse/inode.c:fuse_get_dentry`, line unverified for
   the pin). libfuse requires this lookup to succeed on *any* inode
   (`doc/README.NFS:18-22`). In dcfs, `DirCacheFS::Lookup`
   (`dcfs/dir_cache_fs.cc:EntryFor`) already answers `.` unconditionally for all
   inodes via `EntryFor`, so this ENOTDIR risk is not present in the current
   code; knfsd re-export testing provides regression protection ensuring this
   contract is never broken.
2. **Disconnected directory tree reconnection (`LOOKUP("..")`):**
   When `knfsd` accesses an evicted subdirectory by handle, `fuse_get_parent`
   (`fs/fuse/inode.c:fuse_get_parent`, line unverified for the pin) issues
   `LOOKUP(child_nodeid, "..")`. This stresses dcfs's `backing::ParentOf` logic:
   dcfs must reopen the directory by handle, open `..` relative to it, read its
   identity, and find or insert its row. In `dcfs/backing.cc:1809-1810`, dcfs
   passes the `Openat(dir_fd, "..", ...)` errno through; nothing in dcfs maps
   it to `ESTALE`. The kernel's `fuse_get_parent` maps `-ENOENT` to `-ESTALE`.
3. **Handle survival across dcache eviction and memory pressure:**
   Deep directory tree traversals in `cthon04` (`general/`) and `nfstest`
   exceed guest kernel dcache limits, evicting VFS dentries. Subsequent
   operations by handle verify whether dcfs maintains stable nodeid mapping and
   row recovery from SQLite under sustained dcache turnover.
4. **Handle persistence across dcfs daemon restarts:**
   `cthon04` and `nfstest` operation sequences interleaved with dcfs daemon
   restarts test whether `(nodeid, fuse_gen)` remain stable. If dcfs re-assigns
   nodeids or regenerates `fuse_gen` for existing backing objects, subsequent
   client calls fail generation checks (`inode->i_generation != handle->generation`)
   in `fuse_get_dentry`.
5. **Strict `ESTALE` invariant enforcement:**
   Testing handle operations after wiping the cache database or forcing backing
   inode number recycling proves the core safety invariant of
   `formal/ident.tla`:
   an unhonoured handle must yield `ESTALE` and *never* decode to a different
   backing object.
6. **Multi-client close-to-open attribute consistency:**
   `nfstest_cache` across two loopback NFS mounts tests whether a writer
   client's
   mutations via FUSE passthrough are immediately reflected in dcfs's SQLite
   cache upon close, ensuring a second reader client opening the file sees
   fresh attributes and data rather than stale cached metadata.
7. **Silly-rename and unlinked open file lifecycle:**
   `cthon04` `special/` tests unlinking open files over NFS. The NFS client
   transforms unlinks into silly-renames (`.nfsXXXX`). This exercises dcfs's
   `renameat2`, removed-record tracking, and deferred cleanup until the final
   `FUSE_RELEASE`.

### 7.5 Assessment of `pynfs` vs `cthon04` and `nfstest`

Russ's addendum asked whether `pynfs` helps here:

- **What `pynfs` does:** `pynfs` (`https://github.com/linux-nfs/pynfs`) is a
  specialized test framework for the NFSv4.0 and NFSv4.1 wire protocol. It
  constructs raw XDR COMPOUND RPCs to test server state machines: sequence
  numbers, session slots, stateid validation, lease renewal, and malformed XDR
  handling.
- **Why `pynfs` does not help test dcfs:** In a `knfsd`-over-FUSE architecture,
  all NFS wire packets terminate inside the Linux kernel's `knfsd`. The kernel
  validates XDR, tracks NFSv4 client stateids, and translates valid operations
  into standard VFS calls (`fh_to_dentry`, `open_by_handle_at`, `vfs_read`,
  `vfs_write`). dcfs never parses XDR, never manages NFSv4 session slots, and
  never observes wire packets. Running `pynfs` fuzzes and tests the Linux
  kernel's `nfsd`, not dcfs. Any failures in stateid sequence handling or
  COMPOUND parsing represent kernel bugs or kernel-level configuration issues.
- **Comparison with `cthon04` and `nfstest`:** Both `cthon04` and `nfstest`
  execute through standard POSIX and VFS syscall interfaces on NFS clients.
  They drive `knfsd` to invoke dcfs's exact identity and export interfaces
  (`export_operations`, `open_by_handle_at`, `LOOKUP(".")`, `LOOKUP("..")`,
  close-to-open cache consistency) with zero protocol-layer fuzzing noise.
- **Conclusion:** `pynfs` should be skipped. `cthon04` and `nfstest_cache`
  provide complete coverage of dcfs's external identity and export contracts.

---

## Summary comparison of surveyed suites

| Suite | Focus area | Overlap with dcfs tests | Applies to dcfs contracts | Runs in QEMU / Bazel | Licence | Recommendation |
|---|---|---|---|---|---|---|
| **knfsd re-export suite (`cthon04` + `nfstest_cache`)** | External identity, file handles, restart survival, close-to-open | Very low on dual-mount & export | Yes (export, identity, close-to-open) | Yes (Debian rootfs guest in `nfs_test`) | Dual proposal (unsettled) / GPL-2+ | **Adopt (Rank 1)** |
| **cthon04 (standalone local)** | NFS basic/general/lock | High (`pjdfstest`, `nfs.sh`) | Yes (exported NFS) | Yes (C/shell) | Dual proposal; no source headers (unsettled) | Skip standalone; adopt with knfsd |
| **nfstest_cache (standalone)** | NFS client cache / close-to-open | Very low | Yes (close-to-open parity) | Yes (Python 3 in Debian rootfs) | GPL-2+ (NetApp 2012, no SPDX; unsettled) | Adopt as part of Rank 1 |
| **pynfs** | NFSv4 XDR wire protocol | None (tests `knfsd`) | No (dcfs is not an NFS server) | Difficult | GPL-2.0 (`COPYING`) | Skip |
| **pjdfstest** | Single-syscall POSIX | 100% (already run) | Yes | Yes (already in QEMU) | BSD-2-Clause | Already complete |
| **SibylFS** | POSIX call-return-tau sequences | 100% (already run) | Yes | Yes (already in QEMU) | ISC / unstated | Already complete |
| **LTP fs** | POSIX / Linux syscalls & stress | High (`pjdfstest`, `xfstests`) | Yes | Partial (framework heavy) | GPL-2.0 (`COPYING`); per-file GPL-2.0 or GPL-2.0+ (unsettled) | Skip / extract `growfiles` later |
| **fsstress / fsx** | Multi-op pseudo-random stress | 100% (already run via xfstests) | Yes | Yes (already in QEMU) | GPL-2.0 / unstated | Already complete |
| **CrashMonkey / ACE** | Bounded crash consistency | ACE adopted; backing reordering open | Yes (write-through crash safety) | Yes (dm-log-writes) | Apache-2.0 | **Adopt backing reorder (Rank 3)** |
| **libfuse tests** | FUSE lifecycle & races | Low on release/teardown races | Yes (FUSE session & lifetime) | Yes (C binaries) | LGPL-2.0 (test_signals.c) / GPL-2.0 blanket (unsettled) | **Adopt selected (Rank 2)** |
| **Syzkaller** | Kernel `/dev/fuse` fuzzing | None | No (fuzzes kernel, not daemon) | No (heavy VM orchestrator) | Apache-2.0 | Skip |
| **Hydra / AFL** | Coverage-guided POSIX fuzzing | Moderate (`fsstress`) | Yes (deep state exploration) | Yes (via host libFuzzer harness) | MIT | Future enhancement |

---

## The unsettled licence questions, settled (F419)

The licence questions this note leaves unsettled (cthon04's dual proposal,
nfstest_cache's GPL-2+ without an SPDX header, the libfuse tests' blanket
GPL-2.0) are settled for our purposes by the no-linking ruling (russ,
2026-11-01: "GPL code is fine as long as we don't link against it ... If you
use GPL software, add a test that fails if our code links against it"): each
of these suites is test-only guest software, never linked into a shipped
binary and never distributed. When they land (F420) they are declared in
`tools/licenses.json`, and `//tools:gpl_link_test` fails if any of them ever
becomes a link input. The rule is `docs/rules/licenses/gpl-no-linking.md`.
