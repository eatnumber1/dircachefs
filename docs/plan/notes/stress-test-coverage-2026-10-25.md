# Stress tests: what no other methodology covers completely and soundly

Researched by: claude/claude-sonnet-5-5
Fact-checked by: agy/gemini-3.8-flash-high
Question (russ, 2026-10-25): if the stress tests exist to detect regressions
and to find unknown interleavings, which of what they check is already
completely and soundly covered by another methodology, and what is left.
Read-only research; commits nothing. Inferences are marked INFERENCE; claims
not verified are marked UNVERIFIED.

Terms. COMPLETE: every input in the property's scope is checked (exhaustively
within stated bounds, or by construction). SOUND: a pass implies the property
for the code. Sampling (seeds, hand-written cases) is never complete. A model
property is complete within its bounds and abstractions, and sound for the code
only for actions and runs that trace validation maps and covers.

## Answer in brief

Almost nothing the stress tests check is covered completely and soundly
elsewhere; the redundant checks are by-construction ones (section 5). The
residue is 12 properties (section 3). The stress tests cannot reach the model's
interleavings inside the daemon: the daemon serves one request at a time
(`docs/design.md:1837-1846`). What they reach is real clients, the kernel and
passthrough I/O, and they run those on the default quiet kernel
(`test/qemu/README.md:285-300`).

## 1. The stress tests

Targets, all with two vCPUs and a 512M backing disk on ext4, xfs and btrfs:

- `stress_short_test_<fs>`, medium, checking dcfs build
  (`test/qemu/BUILD.bazel:1364-1380`, `test/qemu/qemu_test.bzl:72-82`).
- `stress_long_test_<fs>`, large, plain build
  (`test/qemu/BUILD.bazel:1384-1392`).
- `stress_random_test_<fs>`, enormous, `manual`, plain build
  (`test/qemu/BUILD.bazel:1394-1405`).
- Host self-checks of the verdict code: `stress_checks_test` and
  `stress_phases_test` (`test/qemu/BUILD.bazel:2026-2060`). A guest check of
  the file comparison: `stress_phase_test`, a `qemu_cc_test`
  (`tools/BUILD.bazel:73-90`). They test the checks, not dcfs.

Input space (`test/qemu/guest/stress.sh:84-113`): short is 4 processes, 250
operations, fsx 2500 operations on 131072 bytes, seed 1; long is 8 processes,
1500 operations, fsx 20000 on 1048576 bytes, seed 20260101; random is 8
processes, 5000 and 50000, seeds from the kernel's pool. fsstress runs its
default operation mix less four XFS ioctls (`test/qemu/guest/stress.sh:186-188`)
and without AIO, io_uring or btrfs subvolume operations
(`third_party/xfstests/README.md:134-137`). One directory tree under the mount
(`test/qemu/guest/stress.sh:181`). fsx runs first, alone (`:146`).

Every verdict emitted (`TEST <name> PASS|FAIL`):

| Check | Asserts | Where |
|---|---|---|
| `mount` | daemon mounts | `test/qemu/guest/stress.sh:128-133` |
| `fsx-completed` | fsx's own byte, size and mmap model held for every operation | `test/qemu/guest/stress.sh:152`, `test/qemu/guest/stress_lib.sh:48-58` |
| `fsx-disabled-features` | the set of features fsx turned off equals a pinned list | `test/qemu/guest/stress.sh:161-171`, `test/qemu/guest/stress_lib.sh:66-78` |
| `fsx-daemon-alive`, `fsstress-daemon-alive`, `daemon-alive-at-end` | `DAEMON_PID` lives (the last one after the restart replaced it) | `test/qemu/guest/stress.sh:135-137,172,202,221`, `test/qemu/guest/lib.sh:425,440,452` |
| `fsx-file-matches-backing` | the fsx file is byte-equal through mount and backing | `test/qemu/guest/stress.sh:173-177`, `tools/stress_phase.cc:18-29` |
| `fsstress-exit` | fsstress exits 0 | `test/qemu/guest/stress.sh:193-198` |
| `fsstress-operations-succeeded` | at least ops/500 successes each of creat, mkdir, link, symlink, rename, unlink, write; no EIO; every other errno allowed | `test/qemu/guest/stress.sh:201`, `test/qemu/guest/stress_lib.sh:104-125` |
| `fsstress-kernel-cache-`, `both-kernel-cache-`, `both-dcfs-cache-`, `restart-matches-backing` | digest of mount equals digest of backing: right after the run, after `drop_caches`, after a restart | `test/qemu/guest/stress.sh:204,208,214,219`, `test/qemu/guest/stress_lib.sh:29-46` |
| `restart-unmount`, `restart-mount` | SIGTERM, unmount, remount | `test/qemu/guest/lib.sh:437-458` |
| `no-reclaim` (short only) | the kernel scanned no page for reclaim | `test/qemu/guest/stress.sh:227-231` |
| `guest-tools`, `stress-mode`, `guest-commands`, `quiesce-thaw` | the guest has the tools and commands; a wrapper set the mode; the freeze before `drop_caches` thawed | `test/qemu/guest/stress.sh:77,117-119`, `test/qemu/guest/lib.sh:33,291` |
| harness verdicts, every guest | kernel oops, BUG or WARNING; `DCFS-INVARIANT-VIOLATION`; out of memory; timeout | `test/qemu/scripts/run-qemu.sh:944,1258,1354,1364` |

The digest covers names, type, mode, link count, owner, size, symlink target,
device numbers, xattrs, mtime and ctime in seconds, and file md5. It leaves out
atime, directory sizes, `st_blocks`, inode numbers, generations and records of
absent names (`test/qemu/guest/stress_lib.sh:8-27`). The restart is a clean
SIGTERM, so recovery meets an empty dirty set
(`test/qemu/guest/stress.sh:216-219`). No CPU or I/O budget names a stress
target (grep of `test/qemu/guest/cpu_budgets.txt` and
`test/qemu/guest/io_budgets.txt`, 2026-10-25). Sanitizer CI jobs run every tier,
so these targets also run under ASan and UBSan (`docs/testing.md:803-810`). A
weekly noisy job reruns small and medium tests three times and large and
enormous once, with the kernel's own writeback and two vCPUs; its failures do
not gate (`.github/workflows/ci.yml:1210-1218`, `docs/testing.md:1158-1160`).

## 2. What the other methodologies establish

| Method | Complete for | Sound for code |
|---|---|---|
| TLC on `formal/` (`formal/README.md:150-300,386-410`) | one directory D, 2 names, 1 to 3 mutations, 1 to 2 crashes (`docs/testing.md:615-616`, configurations `formal/README.md:770-790`), kernel lock; no file contents, files' attributes, links, cross-directory renames, writable opens, out-of-band, failed cache writes (`formal/README.md:242-300`) | only through trace validation |
| Trace validation (`formal/README.md:964-1000,1224-1300`) | the traced runs: forged-request harness without the kernel lock, plus four ext4 guest scripts (`test/qemu/BUILD.bazel:1822-1848`); `UnlinkFailed`, `RenameFailed` and `RenameFailed2` never taken (`formal/README.md:1443`); links, cross-directory renames, failed syscalls end a trace (`formal/README.md:1290-1296`) | sound for mapped actions of traced runs; file part, lifetime, identity and reval validators see harness traces only (`docs/testing.md:521-540`); action counts never asserted and many actions unmapped (F182, F183: `docs/plan/followups.tsv:165-166`) |
| Runtime invariant checker (`docs/design.md:3555-3590`) | state predicates at request ends, in small and medium guests and the harness, on whatever workload ran (`docs/design.md:3625-3629`) | one-way rules only (`docs/design.md:3606-3615`) |
| Harness with `--wrap` hooks (`dcfs/dir_cache_fs_test.cc:11-27`) | the interleavings a test author wrote | n/a (hand-chosen) |
| Fault-site and interrupt sweeps (`docs/testing.md:743,778`) | every call site one workload per operation type reaches, one failure at a time | invariants after each |
| Crash, power, ACE and mixed-fault guests (`docs/testing.md:732-741`) | bounded sequences of two or three operations, then a cut; tree equals backing | real kernel and disks, bounded |
| pjdfstest, SibylFS, xfstests (`docs/testing.md:655-700`) | differential against the backing; per-call and short generated sequences; the full SibylFS run is manual and ext4-only (`test/qemu/BUILD.bazel:1302-1318`); xfstests tests built on fsstress and fsx: generic/117, 469 and 650 are in group `auto` and on no excluded, slow, not-run or expected-failure list (grep of `test/qemu/guest/xfstests*`), so the per-filesystem CI job runs them (`.github/workflows/ci.yml:740-791`, gate `test/qemu/guest/xfstests.sh:28-35`); the others are slow and manual (`test/qemu/guest/xfstests.slow:13-40`) | sampled |
| Hand-written guests, `kernel_facts_test` (`docs/design.md:3658-3686`, `docs/testing.md:701-722`) | chosen cases | chosen cases |
| Other specs: lifetime, identity, reval, durability, instance, interrupt, atime and litmus (`formal/README.md:2142,2345,2581,2877,2982,1830,1554,786`) | each within its own small bounds | trace validators for reval, lifetime and identity see harness traces only; durability and instance have none (`docs/testing.md:521-540`) |
| Seeded and budget guests: `names_random_test`, `fault_ace_mixed_long_test`, `syscall_traces_test`, `request_counts_test`, the budget gate (`test/qemu/BUILD.bazel:774-788,1610,2069,2171`, `docs/testing.md:947-1005`) | random names, seeded fault sequences, exact operation counts of hand operations | none involve fsstress or fsx |
| Mutation testing (`docs/testing.md:881-945`) | a sample; no recorded current score | measures other tests, covers nothing itself |

## 3. The residual catalogue

Each row is a property the stress checks establish that no listed method
establishes completely and soundly. Role: R is regression detection, I is
finding unknown interleavings or states.

| ID | Residual property | Stress check today | Why the others fall short | Role |
|---|---|---|---|---|
| R1 | Attributes of files written through passthrough (size, mtime, ctime, nlink) are current after concurrent random writers, truncates, mmap and unlinks, including at the last FORGET | `both-kernel-cache-`, `both-dcfs-cache-`, `restart-matches-backing` (`test/qemu/guest/stress.sh:208-219`); FORGET wait at `test/qemu/guest/lib.sh:296-310` | writable opens are not modelled (`formal/README.md:242-258`); file actions untraced (F183, `docs/plan/followups.tsv:166`); checker `writable-open` is a state rule (`docs/design.md:3580-3582`); unit and hand guests are chosen cases | R, I |
| R2 | Multi-object namespace agreement: hard links across directories, cross-directory and replacing renames, directory renames with cached subtrees, symlink, mknod, xattrs, after random sequences | the four digest checks (`test/qemu/guest/stress.sh:204-219`) | outside the model (`formal/README.md:259-272`); traces cut at `link` and `cross-directory-rename` (`formal/README.md:1290-1291`); SibylFS and pjdfstest are short or per-call; ACE is length 2 to 3 | R, I |
| R3 | Attribute values, not just validity, in long mixed sequences (nlink, mode, owner, times after link, rename, unlink of children) | digest lines (`test/qemu/guest/stress_lib.sh:8-12`) | the model compares validity, never the stamp's value (`formal/README.md:1207-1213`); pjdfstest checks per call | R |
| R4 | Cache rows of all objects survive a clean stop and cold start unchanged after random load | `restart-matches-backing` (`test/qemu/guest/stress.sh:219`) | the model has the shutdown steps for D only, and guests trace them on ext4 only (`formal/README.md:1337-1340`); hand guests use small trees | R |
| R5 | Kernel and daemon races under real parallel clients (FORGET against lookup, passthrough writers against a sync point's `syncfs`, refresh or setattr, request order across directories); no hang or oops | whole run, `fsstress-exit`, `daemon-alive-at-end`, harness oops and timeout (`test/qemu/scripts/run-qemu.sh:944,1354`) | model has no kernel (`docs/testing.md:606-610`); real daemon is serial (`docs/design.md:1837-1846`); the sync point runs on a request after 5 s (`dcfs/main.cc:81-84`); the quiet kernel drops writeback races (`test/qemu/README.md:285-300`); noisy run does not gate | I |
| R6 | Passthrough data integrity under random read, write, truncate, punch, zero, fallocate and mmap (byte model) | `fsx-completed`, `fsx-file-matches-backing` | dcfs is off the read and write path (`docs/design.md:2155`); the model has no file contents (`formal/README.md:273-276`); other tests are hand-chosen sizes; xfstests runs only generic/469 per filesystem with fsx, and its long fsx runs are slow and manual | R, I |
| R7 | The checker's invariants hold on the states a large random workload reaches (`lookup-count`, `held-fds`, `removed-record`, `open-file`) | daemon aborts, `DCFS-INVARIANT-VIOLATION` (`test/qemu/scripts/run-qemu.sh:1364`); short only | death tests show detection, not absence (`docs/testing.md:343-360`); global recounts of `written_`, `removed_` and open files stop above 1024 entries (`dcfs/testonly/invariant_checker.h:64-69,125`), and the long runs write more files than that (INFERENCE); the lifetime model's traces are harness-only (`formal/README.md:2507-2515`) | I |
| R8 | No ASan or UBSan finding in the daemon while serving a long mixed workload | the targets under `--config=asan` and `ubsan`; a finding while serving kills the daemon and the digests fail | sanitizers run existing tests only; none has this operation mix. Findings at shutdown are not caught (G11) | I |
| R9 | Under backing exhaustion with random operations, no EIO and the cache stays equal to the backing | `fsstress-operations-succeeded` EIO count; digests | `enospc_backing_test` is hand-picked (`docs/design.md:3677`); the fault sweep fails one site at a time; the model has no failed syscalls but create's EEXIST and unlink's ENOENT (`formal/README.md:1296`) | R, I |
| R10 | Reclaim-driven FORGET and eviction while files are written and read | long and random only (`test/qemu/guest/stress.sh:223-226`) | `removed_test`, `destroy_test` use `drop_caches`, not reclaim; the plain build has no checker | I |
| R11 | Which fsx features dcfs lacks: dontcache, unshare, write-zeroes, and that atomic writes need `-Z` | `fsx-disabled-features` | the not-run gate pins collapse, insert, clone and dedupe, not these (`test/qemu/guest/xfstests.ext4.notrun:16,70,79,293`) | R |
| R12 | Every regular file fsstress leaves has its contents equal through mount and backing after concurrent write, mmap, fallocate, punch, copy_range and splice | md5 lines of the digest (`test/qemu/guest/stress_lib.sh:24-26`) | as R6; no hand test mixes these operations on many files | R, I |

Decomposition of the main property, "dcfs and the backing agree after the
same operations". Parts: (a) D-local cache protocol, create, unlink, rename
within D, lookup, readdir, crash, recovery: model-checked within bounds
and trace-validated for mapped actions; not complete (bounds, traced runs),
stress adds scale (INFERENCE: a small-scope argument would justify it, none is
written). (b) multi-object state: R2. (c) attribute values: R3. (d) file
attributes: R1. (e) reply correctness per call: no stress check, see G6.

## 4. Interleavings

The model interleaves requests at every backing syscall and checks every
ordering within its bounds (`formal/README.md:176-190`). The daemon cannot
produce these; the harness produces hand-chosen ones
(`dcfs/dir_cache_fs_test.cc:11-27`). Stress therefore does not search the
model's interleavings. It searches what is outside the model: kernel
serialisation across directories (the kernel serialises one directory, not
all: `docs/design.md:1843-1844`), passthrough I/O that never enters the
daemon, mmap, reclaim and writeback. After coroutines land, the stress tests
become the main real-parallel daemon test (INFERENCE; xfstests generic/650
also runs parallel fsstress). Random seeds
(`test/qemu/guest/stress.sh:100-113`) are the only exploration, and that mode
is manual and runs the plain build.

## 5. Checks covered elsewhere

- `mount`, `guest-tools`, `stress-mode`: by construction; every guest starts
  the daemon the same way (`test/qemu/guest/lib.sh:419-432`).
- Kernel oops, out-of-memory and timeout detection: by construction in every
  guest (`test/qemu/scripts/run-qemu.sh:944,1258`); only the workload is
  stress-specific (R5).
- The first two alive checks are not subsumed: `daemon-alive-at-end` watches
  only the restarted daemon (`test/qemu/guest/lib.sh:425,440,452`), and the
  first daemon's death is caught by later digests only if it dies before them.
- `fsx-disabled-features`, collapse, insert, clone and dedupe entries: pinned
  by the xfstests not-run gate
  (`test/qemu/guest/xfstests.ext4.notrun:16,49,70,79,293`, the same in the xfs
  and btrfs lists).
- D-local cache protocol, part (a): covered within bounds by the model and
  sound for traced actions (`formal/README.md:1224-1230`), so redundant only up
  to those bounds and runs; the stress run is not redundant for larger scale.
- `no-reclaim` asserts a test-validity condition, not a dcfs property
  (`test/qemu/guest/lib.sh:37-45`).

## 6. Checked nowhere that stress could check

- G1: the out-of-band warning count. `no_out_of_band`
  (`test/qemu/guest/lib.sh:177-193`) is called by pjdfstest and sibylfs
  scripts but not by `test/qemu/guest/stress.sh`, whose only writes come
  through the mount.
- G2: inode numbers, generations and handles
  (`test/qemu/guest/stress_lib.sh:14-15`); the mixed-fault identity oracle does
  check handles (`docs/testing.md:741`).
- G3: crash recovery under load. The restart is a clean stop
  (`test/qemu/guest/stress.sh:216-219`). A SIGKILL variant needs no oracle,
  since the backing is the authority.
- G4: the invariant checker in long and random. `qemu_test` takes
  `checked_dcfs` for a large test (`test/qemu/qemu_test.bzl:191-193`).
- G5: trace validation of a stress run, on the traced initramfs
  (`test/qemu/BUILD.bazel:1803-1830`). fsstress's failed syscalls would cut
  traces early: a failed syscall is category `failed`
  (`formal/README.md:1230-1233,1290-1296`).
- G6: reply-level differential. fsstress prints every errno
  (`test/qemu/guest/stress_lib.sh:80-102`) but no check compares it with a
  native run; INFERENCE: with one process the run is repeatable on a twin
  backing disk. UNVERIFIED.
- G7: that the second digest was answered from dcfs's cache. The check
  compares trees, and nothing counts backing reads (contrast the zero-sector
  assertions, `docs/design.md:3658-3686`), so a daemon bypassing its cache
  passes `both-dcfs-cache-matches-backing`.
- G8: sub-second times, atime, directory sizes, `st_blocks`
  (`test/qemu/guest/stress_lib.sh:14-22`).
- G10 (low): the digest oracles do not fail closed. `names-dump` prints errors
  as lines and exits 0 (`tools/testutil.c:2503-2504,2518-2519,2570-2573`), and
  a failed `stat` or `md5sum` drops its line
  (`test/qemu/guest/stress_lib.sh:21-26`), so an error on both sides compares
  equal.
- G11: the daemon's exit status and stderr at both shutdowns. The log is
  printed only on failure (`test/qemu/guest/stress.sh:45-46,53-57`), and the
  exit status is ignored (the first daemon: `test/qemu/guest/lib.sh:438-439`;
  the second, in the exit trap: `test/qemu/guest/stress.sh:62-65`).
- G12: negative lookups: records of absent names are left out
  (`test/qemu/guest/stress_lib.sh:15-17`).
- G13: no CPU or I/O budget names a stress target (section 1).
- G9: the hard-link topology: the digest has link counts but no inode numbers,
  so which names share an object is not compared
  (`test/qemu/guest/stress_lib.sh:8-27`).

## 7. Limits of this note

Counts and rows from `docs/testing.md` are dated 2026-10-18
(`docs/testing.md:6-8`); the group of generic/117, 469 and 650 was read in the
pinned xfstests sources (`tests/generic/<n>`, line 11, 17 and 11 of the
respective files, the `_begin_fstest` line), which are in Bazel's external
cache, not in this repository; the
model and trace claims were read from `formal/README.md`, not re-run. No test
was run. Per F189 (`docs/plan/followups.tsv:172`), no "covered elsewhere" row
of section 5 may be used to shrink a stress test until a mutant breaking that
property is shown caught by the claimed method.
