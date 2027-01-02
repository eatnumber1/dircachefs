# How dcfs's correctness is established

This document is for a reader who wants to judge whether dcfs is correct, or
on the way to being so, and who would rather check than trust. It lists every
testing and verification regime the repository runs, says what each one
checks and what it cannot, and gives the file, Bazel target, CI job or plan
step where each claim lives. A count that moves with every change is not
given: the commands in
[How to check these claims yourself](#how-to-check-these-claims-yourself)
print it. A number that is given is dated or is read from a file named beside
it.

Two rules govern how to read it.

- **Enforced versus planned.** A statement in the present tense describes
  something that exists and runs. Planned work is named as planned, with its
  plan step (`docs/plan/phases/`), and appears in
  [Known gaps and open risks](#known-gaps-and-open-risks) against the gap it
  would close. Nothing here is a result from production use.
- **What "passes" means.** A passing test is evidence, not proof. The
  [formal model](#the-formal-model) is a proof only within its bounds and
  its abstractions, both of which are listed. The
  [known gaps section](#known-gaps-and-open-risks) is the part to read first
  if you are deciding how far to trust the rest.

Style and maintainability enforcement (linters, clang-tidy, the style rules,
code review as a style gate) is the subject of
[`docs/maintainability.md`](maintainability.md). Mutation testing and
coverage overlap with it and are covered here.

## Contents

- [What is being tested](#what-is-being-tested)
  - [Assumptions the tests do not
    question](#assumptions-the-tests-do-not-question)
  - [The invariants that matter](#the-invariants-that-matter)
- [Which regime checks which invariant](#which-regime-checks-which-invariant)
- [Test tiers and where they run](#test-tiers-and-where-they-run)
- [QEMU guests](#qemu-guests)
  - [Other kernels](#other-kernels)
- [Unit tests, fakes and fault injection](#unit-tests-fakes-and-fault-injection)
- [The formal model](#the-formal-model)
  - [What exists](#what-exists)
  - [Configurations and state counts](#configurations-and-state-counts)
  - [The models check themselves](#the-models-check-themselves)
  - [Findings of the model](#findings-of-the-model)
  - [Trace validation: does the code do what the model
    says?](#trace-validation-does-the-code-do-what-the-model-says)
  - [What the model does NOT cover](#what-the-model-does-not-cover)
  - [Planned: unit tests of the specification (step
    12.27)](#planned-unit-tests-of-the-specification-step-1227)
- [Differential testing and conformance](#differential-testing-and-conformance)
- [Crash and fault testing](#crash-and-fault-testing)
- [Cancellation and interruption](#cancellation-and-interruption)
- [Sanitizers](#sanitizers)
- [Coverage](#coverage)
- [Mutation testing](#mutation-testing)
- [Cost and I/O budgets](#cost-and-io-budgets)
- [Stress, soak and benchmarks](#stress-soak-and-benchmarks)
- [Supply chain](#supply-chain)
- [Process guarantees](#process-guarantees)
- [Known gaps and open risks](#known-gaps-and-open-risks)
- [How to check these claims yourself](#how-to-check-these-claims-yourself)

## What is being tested

dcfs (`README.md`, `docs/design.md`) is a FUSE filesystem that mirrors one
backing directory tree and answers metadata operations from a persistent
SQLite cache, so that the disks holding the tree only spin up for file
contents and writes. File contents go from the kernel straight to the backing
file through FUSE passthrough; dcfs never copies them. It is a write-through
cache: the backing filesystem is the only authority, and deleting the cache
database at any time, even mid-operation, must never lose or corrupt data
(`docs/design.md`, "Goals and non-goals"). It runs as root and is meant to be
exported over NFS, so its file handles survive restarts and a handle that
cannot be honoured fails with `ESTALE`.

The specification is, in the project's words, "behave like the backing, only
faster" (`docs/design.md`, "Behave like the backing, only faster"; [behave like
the backing](/docs/rules/design/behave-like-backing.md)). For each operation:
with dcfs out of the loop, what does the backing filesystem do, over time? dcfs
does that, with the same results (errnos, attributes, inode numbers), the same
incremental shape (a listing streams pages), the same interruptibility, and no
stronger or weaker guarantees. This gives the testing a concrete oracle: the
backing filesystem itself, run without dcfs. Where a claim about the backing,
the kernel or POSIX is made, it cites its source (a man page, POSIX text, or the
kernel, as [how to cite the
kernel](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/style/kernel-citation-form.md)
sets out), and where it can be measured a native differential test backs it
([behave like the backing](/docs/rules/design/behave-like-backing.md)).

### Assumptions the tests do not question

These are stated in `docs/design.md`, "Assumptions", and every regime below
tests dcfs under them, not against them.

- Exclusive access: the backing tree changes only through dcfs. Out-of-band
  changes are detected where that is free and otherwise unnoticed; the
  revalidation model shows which cached answers do not survive them
  ([reval](#the-formal-model)).
- One daemon per cache database (an `flock`), run as root.
- Linux 6.18 LTS or later with FUSE passthrough. Development and the local
  gate use the 6.18 build of `@bedrock//third_party/linux`. CI also runs
  guests on the newest stable release ([Other kernels](#other-kernels)).
- The backing filesystem keeps its promises: `fsync` makes the file or the
  directory's names durable, `syncfs` all earlier changes, file handles reject
  stale inodes, inode numbers are unique. Nothing is assumed about the order in
  which unsynced changes persist.
- Single-threaded request handling today. Concurrency is modelled (requests
  interleave at every backing syscall, as they will under the planned
  coroutines) but not exercised by the real daemon
  (`docs/design.md`, "Concurrency, today and with coroutines").

### The invariants that matter

| Invariant | Statement | Source |
|---|---|---|
| Write-through | A mutation reaches the backing filesystem before the cache records it, in three phases: (1) mark the affected records unknown and insert the inodes into the durable `dirty` table, committed durably before the syscall; (2) the backing syscall, as the caller; (3) record the new state, then reply. | `docs/design.md`, "The write-through protocol" |
| Tri-state records | Every cache record that mirrors the backing filesystem is present, absent or unknown. A mutation sets it unknown before the syscall and present or absent after. Nothing is served from an unknown record. | [tri-state records](/docs/rules/style/tri-state-records.md); `docs/design.md`, "The schema" |
| Never serve what the backing does not have | Nothing served from the cache disagrees with the backing filesystem, also after a daemon crash, a kernel crash or a power loss. A crash may cost re-reading, never a wrong answer. | "Goals and non-goals" |
| Dirty set and recovery | A dirty row may be cleared only by a sync that covers it and began after its mutation's syscall returned, and by the filesystem's proof that the sync succeeded. Startup recovery forgets what the dirty set names, terminates, and is idempotent. | "Sync points"; "Crashes, power loss and recovery" |
| Sync points | The periodic sync point and `FSYNC`/`FSYNCDIR` make the right things durable in the right order; the cache's durable point follows the backing sync. | "Sync points" |
| Crash consistency | The cache database comes back as a prefix of its commits, an acknowledged synced commit is never lost, and the backing filesystem comes back as its own regime allows. | "A power loss or kernel crash" |
| Identity | A `(nodeid, generation)` never stands for two objects; a handle reaches its object or `ESTALE`, never another object and never `EIO`. | "Identity model" |
| Credentials | Permission outcomes for callers equal the backing filesystem's; the kernel's `default_permissions` check reads cached attributes that must be current. | "Caller credentials" |
| Cancellation | A request the kernel can interrupt on the backing can be interrupted on dcfs, at interruption points just before a backing syscall and never between a mutation's syscall and its phase 3; cancellation never breaks the tri-state rule. | [requests are cancellable](/docs/rules/style/requests-cancellable.md); `docs/design.md`, "Cancellation" |
| Bounded memory | A request's working memory is O(1) in the size of the files and directories it touches. | "Bounded memory" |
| Cost | Warm metadata operations touch no backing disk; costs grow no faster than the backing's. | "Goals and non-goals"; budgets below |
| File names are bytes | No name, link target or xattr name is treated as text. | "File names are bytes" |

## Which regime checks which invariant

Each row names the regimes that bear on an invariant and where they live. A
regime is listed only where it can fail for a violation of that invariant. The
sections after this table describe each regime, its bounds and its blind spots.

| Invariant | Regimes | Where |
|---|---|---|
| Write-through protocol (three phases, order) | TLA+ model with effect-point properties; trace validation of the code against the model; runtime invariant checks in the small/medium tiers; fault sweep by call site; ACE and mixed-fault sequences; mutation testing | `formal/dcfs.tla`; `formal/Trace.tla`; `dcfs/testonly/invariant_checker.cc`; `//dcfs:dir_cache_fs_fault_sites_test`; `//test/qemu:fault_ace_*`; `tools/mutation/` |
| Tri-state records | Model (`TriState`, `CacheNeverWrong`); invariant checker (`tri-state`); mutation testing of `metadata_cache.cc`; e2e tests that compare the served tree with the backing | `formal/MC_small.cfg`; `dcfs/testonly/invariant_checker.cc`; `test/qemu/guest/{create,rename,setattr,write}.sh` |
| Never serve what the backing lacks, also after crashes | Model (`CrashSafe`, `CrashRefines`, `CacheNeverWrong`) across three backing crash regimes; `crash_test`, `power_test`, power-cut tests (dm-flakey, and a real QEMU kill with a second boot); `power_cut_pairs_test` (every state of both disks at one instant); `sqlite_durability_test` for the cache database; ACE sequences; stress runs | `formal/MC_crash_*.cfg`; `test/qemu/guest/{crash,power,sqlite_durability}.sh`, `test/qemu/guest/{fault_ace,fault_power,stress}_test.cc` |
| Dirty set, recovery | Model (`DurableSetSound`, `RecoveryIdempotent`, `RecoveryTerminates`, `ClearOnlyAfterSync`, `RecoveryForgetsDirty`); invariant checker (`dirty-set`, `open-file`, `writable-open`); `power_test`; `fault_ace_mixed_test`; crash-during-recovery trace test | `formal/MC_recovery.cfg`; `//dcfs:dir_cache_fs_crash_during_recovery_test` |
| Sync points, fsync | Model (sync actions; `FsyncedCacheDurable`; the durability model); Ferrite litmus programs; `no_stronger` pinned non-guarantees; `fault_power_test`; `fault_freeze_test` | `formal/MClitmus.tla`, `formal/durability.tla`, `formal/known_bugs/*fsync*` |
| Crash consistency of the cache database | `sqlite_durability_test` (dm-log-writes replays, write subsets, torn writes, forged WALs) against the model's abstraction; `fault_write_test` | `test/qemu/guest/sqlite_durability_test.cc`, `test/qemu/crash_states.c` |
| Identity (nodeids, generations, handles) | `ident.tla` and its trace validator (forged-request harness traces only); `lifetime.tla` for nodeids and FORGET; `handles_test`; NFS test; the identity oracle in the mixed-fault sequences | `formal/ident.tla`, `formal/lifetime.tla`; `test/qemu/guest/{handles,nfs,fault_ace_mixed}_test.cc` |
| Credentials, permissions | `credentials_test` (two unprivileged users against the backing); pjdfstest; `reval.tla` for the cached mode the kernel's `default_permissions` check reads; xfstests | `test/qemu/guest/credentials_test.cc`; `formal/reval.tla` |
| Cancellation | Model (`InterruptBound`, `InterruptedReplies`, `InterruptActedOn`, `GuardsBalanced`, reachability of each interruption point); forged `FUSE_INTERRUPT` tests; interrupt sweep; `cancel_test` | `formal/MC_interrupt*.cfg`; `//dcfs:dir_cache_fs_interrupt_sweep_test`; `//test/qemu:cancel_test_uml` |
| Bounded memory | `memory_test` (bytes per inode, a second tree adds no more than half); `ReaddirWorkTest` (warm listings' SQLite steps linear in the entries); `readdir_boundary_test` (a listing across reply-buffer boundaries equals the backing's); `names_test` | `test/qemu/guest/{memory,readdir_boundary}.sh`. The slope-at-zero allocation test is planned (26.41) |
| Cost: warm metadata touches no disk | Zero-sector assertions in most e2e tests; syscall, FUSE-request and SQL budgets; I/O budgets; slope tests | `test/qemu/guest/*budgets.txt`; `//dcfs:dir_cache_fs_slope_test` |
| Behave like the backing | pjdfstest and SibylFS differential on three filesystems; xfstests `generic`; native differential tests in the guest suites; `kernel_facts_test` | [Differential testing](#differential-testing-and-conformance) |
| File names are bytes | `names_test`, `names_random_test` (seeded random-byte names, compared byte for byte); the banned-symbol and raw-syscall checks | `test/qemu/guest/names*_test.cc`; see `docs/maintainability.md` |

## Test tiers and where they run

A test's Bazel `size` is its tier, and every QEMU test macro refuses a missing
`size` and any `timeout` of its own: its class is its row of `test/qemu/guest_limits.bzl`
(`test/qemu/README.md`, "Test tiers", "Guest timeout"). `.bazelrc` maps
a config to a tier: `--config=fast` runs `small` (`test:fast`).
`--test_size_filters=small,medium` runs `small` and `medium`, and plain
`tools/bazel test //...` runs everything not tagged `manual`. F304-6
(`docs/plan/notes/f304-sizing-2026-10-31.md`) set each size from the measured
time, four tests at a time: small under 60 s, medium under 300 s, large under
900 s.

| Tier | Examples |
|---|---|
| small | unit tests; the ext4 variant of most e2e tests; most TLC runs, all of them self-checks (premises, known bugs, limitations, interruption-point reachability, litmus programs) and none of the main protocol configurations; the hand-written trace-log tests |
| medium | the xfs and btrfs variants; pjdfstest (five shards per file system); the forged-request trace harness; most TLC configurations |
| large | TLC configurations of 5 to 15 minutes (`large_test`, `nolock_test`, `interrupt_*`), `idle_long_test`, `bench_full_test` |
| enormous | the xfstests shards |

Commands that print the counts (`bazel query 'tests(//...)'` by `size`, the
`manual` ones, the TLC runs and the trace validation tests) are in
[How to check these claims yourself](#how-to-check-these-claims-yourself).
The `e2e` tag marks the targets that boot a guest. Tests tagged `manual` run
only when named (the weekly families below, the slow and the native xfstests
shards, the full SibylFS shards, the `xfstests_dev*` targets,
`stress_random_test_<fs>`, the kernel-bug reproducers, `bench_write_test`,
`sync_point_cost_test` and the TLC bisections and combined runs under
`//formal`).

The history gate prints `history gate: slow in this run:` lines for tests that
ran over 300 s. Each is the wall time of one run on whichever remote executor
took the test, which varied 0.45 to 6.1 times between two gates of
2026-12-17 (F1567), so it is advice about that run and says nothing about the
test. The gate cannot normalize it: a guest's `CALIBRATION` line is in the
test log, which `--test_output=errors` does not print for a passing test.

A landing started by hand gives itself, and the Bazel servers of its lane, a
CPU group of its own while it runs (`dcfs-landing-PID.scope`, weight 300, one
`busctl` call to the user's systemd), so that the dozen other Bazel commands of
this machine do not starve it; when it ends, the servers that live on go to a
group of weight 100 in the slice all lanes share. With the same three commits
at a load of 70 to 90 the run set took 67 s instead of 295 s, the coverage
analysis 236 s instead of 360 s and the diff coverage 304 s instead of 499 s
(2026-12-24, with weight 1000). It changes speed only: a call that fails is one
line, and no verdict reads it. CI's modes ask for none
(`tools/history_gate_main.cc`, "CPU group").

| Where | What runs | Source |
|---|---|---|
| Developer loop | `tools/bazel test --config=fast //...` (about a minute once built, with KVM); `--test_size_filters=small,medium` before review | `AGENTS.md`; `docs/plan/process.md`, "Running tests" |
| Before main moves | the history gate (`.git/hooks/history_gate`): the range checks (commit subjects, the coverage baseline and gated lists, `Weakens:` trailers, the diff coverage of `tools/` changes, the untagged dependents of the static analyzer, the analysis of the tree under `tools/bazel coverage --nobuild`), then every test of the tree at the tip through Bazel, the manual ones of `//:presubmit` (`BUILD.bazel`: the models that take minutes and the push set of the kernel variants) among them, remotely under `//tools:stage` (a result Bazel serves from its cache is a pass) | `AGENTS.md`, "How a change lands"; `tools/history_gate_main.cc` |
| CI (GitHub Actions) | every job, per push and weekly, with what each runs and needs | `docs/ci.md`; `.github/workflows/ci.yml` |
| Mutation rotation | a seventh of all mutants a night | `mutation.yml` |
| By name only | the `manual` targets: `bazel query 'attr(tags, manual, tests(//...))'` | |

CI runs on pushes to main, on pull requests from forks, every night and weekly
(`ci.yml`, `on:`). What gates a change is the history gate that runs on
russ's machine before main moves (`AGENTS.md`, "How a change lands"); CI is
the check of what got pushed, and a red run on a merged commit is fixed
first (`AGENTS.md`, "A broken main"). In this document
"gate" means what turns that gate or a CI run red. `--config=fast` runs none
of the main protocol configurations of the model: every one is medium or
large.

Tests that run in no push job: the slow xfstests shards, the native-run
xfstests shards, the full SibylFS run, the `xfstests_dev*` targets, the TLC
bisections of the state-merging `VIEW`, `stress_random_test_*`, the
kernel-bug reproducers and `bench_write_test`. They exist to be run by hand
or to guide work (xfstests slow shards: `test/qemu/README.md`, "xfstests
(Phase 17)").

## QEMU guests

**Why.** dcfs needs root, `open_by_handle_at`, `FS_IOC_GETFSUUID` and FUSE
passthrough, and many tests need control over the kernel (dm-flakey,
dm-log-writes, fsfreeze, power cuts). So every dcfs test, unit tests included,
boots a guest and runs there as root: `docs/design.md`,
"Everything runs in QEMU". No code path exists only so a test can run on the
host. Checks that need neither root nor the kernel (the model checker,
formatting, the gates' Python self-checks) run on the host.

**What boots.** The runner is `@bedrock//test/qemu:run_qemu`. The guest uses
QEMU's `microvm` machine with qboot and direct PVH kernel boot, virtio-mmio
disks, a trimmed kernel, KVM and a small amount of memory; it reaches
userspace in about a second (`test/qemu/README.md`, "Fast boot"). The kernel
is a build of kernel.org's 6.18 release (`@bedrock//third_party/linux`), and
QEMU, busybox, the mkfs tools and the firmware are Debian trixie packages of one
snapshot (`@bedrock//third_party/debian/README.md`). The other guest kernels are
built by Bazel from kernel.org's sources too (`@bedrock//test/env:kernel.bzl`,
`KERNELS`): a User-Mode Linux 6.18 (`@bedrock//third_party/linux/README.md`,
"User-Mode Linux"; the `_uml` targets, with time travel, below) and the newest
stable release, which the variants
of the guest tests run on in CI ([Other kernels](#other-kernels)), and two 6.18
variants for the tests that need what only they provide (no NFS client,
`failslab`). Bazel fetches and verifies them (each `.deb` by its
sha256); each kernel's required options are checked against its built config
(`@bedrock//third_party/linux:qemu_6_18_config_test` and its siblings). Nothing
is a host tool. No guest is built on Alpine or musl.

### Other kernels

Develop on 6.18: the local gate and every test you run while working use it
alone (russ, 2026-12-22: "run only against 6.18 in normal development, and use
CI to detect regressions against other kernel versions"). Each QEMU guest test
has a variant on 7.3.9 (`NAME_latest`),
declared by `qemu_test` and `qemu_cc_test` (`test/qemu/kernel_variants.bzl`);
all of them are `manual`, so no `tools/bazel test //...` runs one. CI runs them
by tag, `ci_test_driver --tag=T --include-manual`: `dcfs-kernel-push`, the push
set (the `PUSH` table, chosen by what differs between kernels, and every kernel
facts variant), on every push to main, and `dcfs-kernel-7-3`, every latest
variant, nightly. The push set retains two 6.12 guests until F1431 D2. The
history gate runs the push set too, as part of `//:presubmit`, and Bazel's cache
serves what the range does not reach. It runs no other variant, so a guest test
outside the set that fails on another kernel alone is found by the night. A
variant that does not exist is in `NOT_ON` with its reason (`kernel_not_on.txt`,
which only shrinks), and one that is off by `kernel_series = "reason"` is in
`kernel_series_off.txt`, which only shrinks too.

If a change is about what another kernel does (a kernel fact that moved), run
the variants it is about, by name, with the kernel of each in the commit message
(for example `tools/bazel test //test/qemu:handle_open_test_latest`), never a
whole kernel tag. Anything else is left to the push set and the night.

**Filesystems under test.** Disks are made by Debian's `mke2fs`, `mkfs.xfs` and
`mkfs.btrfs`, so every e2e test of the matrix macros runs on ext4, xfs and btrfs
(for most of the matrices the ext4 variant is `small` and the others
`medium`; the rest, among them xfstests, are larger throughout; pjdfstest is
`medium` on all three since F304). RAM disks (step
26.17) let the budgeted tests avoid the host's disk. Tests that act on the disk
below the filesystem use device-mapper targets in the guest (dm-flakey,
dm-error, dm-delay, dm-log-writes).

**Test shapes.** `qemu_cc_test` wraps a GoogleTest binary in a per-test
initramfs (`test/qemu/qemu_cc_test.bzl`). `qemu_test` runs a
program of its image against the real daemon. The guest tests are C++:
`@bedrock//test/qemu:guest/guest.h`
provides `DaemonMount::Start/Unmount/Crash/Log` (a mount awaited on the mount
table and the daemon's exit, never on a time; `StartDcfsMount` of
`dcfs_mount.h` starts dcfs's), `InChild` (run a function in a
forked child, optionally as another uid/gid/groups, with its `Status` carried
back whole), `Snapshot`, `CompareTrees` and `ExpectSameAsBacking`. A new
`*.sh` under `test/qemu/` is refused by `//tools/repo_shape` unless
`tools/repo_shape_guest_shell.txt` lists it, and the list only shrinks. Most
new guest tests are C++ (`test/qemu/guest/*_test.cc`, among them
`guest_test.cc`, `removed_test.cc` and the `kernel_facts_*` tests); the
existing shell tests are being ported (plan M2).

**Which dcfs a guest runs.** `small` and `medium` tests (and the large ACE
tests, `test/qemu/README.md`) boot
`//dcfs:main_static_checked`, the testonly build that installs the runtime
invariant checker (below); `large` and `enormous` boot the plain build that
ships. `memory_test` boots the plain build because
it measures what ships (`test/qemu/README.md`, "Which dcfs a guest runs").

**Verdicts should be made of events, not time.** The project's rule (russ,
2026-10-17) is that a test's verdict counts events and never depends on host
load; time appears only as a hang guard. The rule is not yet fully met; the
exceptions are listed after the mechanisms. The mechanisms:

- A guest is stopped after `TEST_TIMEOUT` less 60 s (a later boot of a test
  of several, after what is left of it), which is the hang guard
  (`test/qemu/README.md`, "Guest timeout"); xfstests has no limit of its
  own per test ("xfstests (Phase 17)").
- Every guest test has the same one-hour time limit (Bazel `eternal`); one
  that fires is reported as `HANG-SUSPECTED`, not as a failed test
  (`test/qemu/README.md`, "Guest timeout").
- A run that lost 20% or more of its wall time to host CPU pressure is marked
  `load-starved`, a diagnostic: it is never failed for it
  (`test/qemu/README.md`, "Load starvation"). No run is held to a CPU time
  (below).
- The `_uml` targets run the guest on User-Mode Linux with
  `time_travel = "ext"`: the guest's clock jumps over waits, its disks
  answer at latencies the runner fixes, and two boots must print the same
  request stream
  (`test/qemu/README.md`, "A UML guest with time travel"). `cancel_test_uml`,
  `cancel_inventory_test`, `mount_dcfs_test_uml`, `nfs_test_uml`, the pynfs
  shards, `idle_long_test_uml` and the pjdfstest `chown` shards have no QEMU
  run. The same holds for `cthon04_tlock1_ext4_nfs3_uml` and
  `cthon04_tlock1_ext4_nfs4_uml`. Both run the three Connectathon lock
  binaries on the plain export and through dcfs. The local cell keeps QEMU.
- The kernel is made quiet: writeback timers, expiry and the vCPU count are
  fixed so that a test's behaviour and coverage depend on nothing but the test
  (`test/qemu/README.md`, "A quiet kernel"; self-check
  `//test/qemu:quiet_kernel_test`). The weekly `noisy` job undoes exactly
  that, with one knob (`DCFS_NOISY=1`), to shake out the races the quiet
  kernel hides.
- bedrock's check `shell_sleeps` allows no bare `sleep` in guest shell; the
  project forbids timers and retry loops in production code (`docs/style.md`
  1.11, 1.12).

Open exceptions, where a verdict still depends on time: about 26 guest scripts
whose `sleep` stands in for an event; and the further verdicts on time the step
26.36 audit found outside that list (`docs/plan/phases/26-bumpers.md`, 26.36
A-H, and step 26.43, "Load-agnostic to zero", of which row F830 took over a
part).

**Gates have self-checks.** The rule is that every gate (a test or check whose
job is to reject something) ships a committed self-check that feeds it known-bad
input and requires failure, because several gates once passed vacuously
(pjdfstest ran while busybox's `tail -1` did not exist; an ASan benchmark passed
while dcfs was OOM-killed). The table in `test/qemu/README.md`, "Gates and their
self-checks" lists them; a gate without one is a review finding
(`docs/plan/process.md`, step 5). The rule is enforced by review, not by a
mechanical check.

## Unit tests, fakes and fault injection

**Where they are.** `dcfs/*_test.cc` (58 files on 2026-12-19) and the
`testonly/` directories' own tests, 4,680 `TEST`, `TEST_F` and `TEST_P`
invocations in 288 files under `dcfs/`, `test/`, `bench/` and `tools/` on
that day (`git grep -E '^\s*(TEST|TEST_F|TEST_P)\('`). They run in guests as
`qemu_cc_test`, or as `wrapped_qemu_cc_test` where a link-time fake is in the
binary (`test/qemu/wrapper_calls.bzl`). The tests of
`DirCacheFS` are in a file and a target per subject
(`dcfs/dir_cache_fs_*_test.cc`) over one fixture
(`dcfs/testonly/dir_cache_fs_test_fixture.h`). `--gtest_filter` splits
`dir_cache_fs_sweep_test.cc` into the fault, crash and interrupt sweep targets
in `dcfs/BUILD.bazel`, and makes the trace targets of the files that record
traces.

**Fakes, not mocks.** The project bans mocks
([fakes, not mocks](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/style/fakes-not-mocks.md)). Dependencies are
injected and replaced by small fakes in `*_test.cc` or in `testonly/`
directories whose targets set `testonly = 1`; test-only code never lives in
production files, and no production comment may justify code by tests
(`//tools/repo_shape`, `docs/style.md` section 8). Test seams are real
features: the protocol observer `Context::events` (`dcfs/protocol_events.h`) is
a no-op in production, and the daemon runs it. The harness drives libfuse with
forged requests (no kernel, no mount), which is how interleavings the
single-threaded daemon cannot produce today are exercised.

**Syscall fault injection** is link-time. Each fault test links with
`-Wl,--wrap=<symbol>` fakes in a target of its own, so that the wrap affects
no other test; the wrapped symbols are in the `linkopts` of the targets in
`dcfs/BUILD.bazel` (among them `fsync`, `getxattr`, `listxattr`, `readlinkat`,
`ioctl`, `fstatfs64`, `fork`, `waitpid`, `flock`, `unlinkat`, `setsid`,
`fuse_reply_none`, `pidfd_open`, `poll`, and, for the `dir_cache_fs_*`
targets, `name_to_handle_at`, `open_by_handle_at`, `statx`, `syncfs` and the
calls through which `backing.cc` reaches the backing). A wrapped target
declares what its run covers (`wrappers = "suite"`, `"scenario"` or `"off"`),
and `bedrock/testonly/wrapper_calls.h` fails the run when a wrapper that should
fire never did, so a fault branch cannot go unexercised unseen
(bedrock's check `wrap_binds`). Each wrapped call aborts the harness if a
transaction or statement cursor is open (`NoTransactionAt`,
`dcfs/testonly/fs_faults.cc`), so a wrapped backing call made inside a
transaction fails there. The backstop does not detect a backing syscall added
without its hook outside a transaction (`docs/design.md`, "Runtime invariant
checks"). This is a decision, not a gap: `docs/design.md` "Syscall fault
injection stays link-time (russ, 2026-10-16)". Step **25.41**
(`docs/plan/phases/25-style-convergence.md`) proposes replacing the wraps with
injected syscall interfaces; it is not built.

**Runtime invariant checks (step 26.2).** The testonly checking build and the
forged-request harness install `InvariantChecker` (dcfs/testonly)
(`dcfs/testonly/invariant_checker.{h,cc}`). It checks, at every backing
syscall (`no-transaction-at-backing-call`), that no transaction or cursor is
open and that every inode with a mutation in flight has its dirty row; at an
unlink's, rmdir's or rename's phase 1, `no-phase-1-refusal`; and, after every
request for the rows it changed, the invariants named
`no-transaction-at-request-end`, `tri-state`,
`identity`, `dirty-set`, `open-file`, `writable-open`, `lookup-count`,
`held-fds` and `removed-record`; and over the whole database at `Startup`'s end
and after `DESTROY`. A violation aborts the daemon and `run-qemu.sh` fails the
run on the console line `DCFS-INVARIANT-VIOLATION` whatever the guest script
said. The checks also run after every injected failure of the fault sweep.
Each invariant has a death test that breaks it on purpose
(`DirCacheFSDeathTest.*` and `HalfABirthTimeDeathTest`). Not checked by the
checker, and said so in `docs/design.md`: "the dirty set equals the unknown
rows" is not an invariant of this design, and nothing in the checker sees the
order of a mutation's phases (the trace validator does). The checks are not
in the build that ships.

## The formal model

The formal model is the strongest evidence for the protocol and the one whose
limits are most precisely known. `formal/README.md` (written to assume no TLA+
background) is the reference; this section is the
summary a reader needs to judge it. The checker is TLC, run on the host on a
pinned JDK (`third_party/tlaplus/`); each Bazel test judges one TLC run, both
made by the `tlc_test` macro (`third_party/tlaplus/tlc.bzl`), host-only, so it
is excluded from sanitizer and coverage builds. The run is a build action, so a
model runs again only when it, TLC or the JDK changes, and not when the judge
or a library of ours does. Two small models are also proved at every bound, by
Apalache (`formal/README.md`, "The proofs by induction").

### What exists

| Module | Models | Lines |
|---|---|---:|
| `formal/dcfs.tla` (root `MC.tla`), the head of a ten-module `EXTENDS` chain (`dcfs_base` to `dcfs_steps`) | The write-through protocol for one directory D: three-phase mutations, fills and their guards (`CanFill`, `Mutation::Owns`, the completeness epoch), the durable dirty set and its fast path, sync points, crashes that keep any prefix of each disk's unsynced writes, `StartRun`/`RecoverDirty`/`FinishRun`, plus extensions: a regular file F (access times, step 23.8), born-dirty creates (23.11), interrupts and interruption points (22.5) | 4,448 over the ten modules |
| `formal/reval.tla` | What dcfs reuses across a change of the backing's state: shared descriptors and their access mode, the cached mode `default_permissions` reads, cached negative entries and complete listings | 504 |
| `formal/reval_exec.tla` | `reval.tla` with an exec through dcfs beside programs that write the file, by an open or by a mapping that outlived it: when the exec has to be refused, and when it must not be | 281 |
| `formal/lifetime.tla` | Nodeids the kernel holds: lookup counts, `FORGET`/`FORGET_MULTI`, removed records, the written-file set and its held descriptors, `DESTROY`, startup sweep | 731 |
| `formal/ident.tla` | What a nodeid and generation stand for: minting, inode recycling, NFS handles, crashes, power loss, cache wipes, out-of-band changes, for today's identity and Phase 14's | 1,637 |
| `formal/durability.tla` | A clock on the cache database's durability: how old a commit a power loss can take | 555 |
| `formal/cachefs_wal.tla` | SQLite's WAL on the cache filesystem (ext4, xfs, btrfs) and its recovery: the crash contract that `dcfs.tla` takes as an axiom (`dbOpts`) | 659 |
| `formal/instance.tla` | A crash's release of the daemon's locks one by one, and what the umount helper's wait for the daemon's lock file means | 571 |
| `formal/subvol_pins.tla` | The attributes of btrfs subvolumes served as stubs, from descriptors pinned on the subvolumes' roots | 422 |
| `formal/listing.tla` | A directory listed in parts: what a reader that goes from offset to offset gets while fills end early and names change | 311 |
| `formal/handle_walks.tla` | The kernel's own walk to what a handle below a `mountpoints` name leads to, while native programs change what is there: every handle opens, and a program finds only what is held and at that name | 166 |
| `formal/hidden_names_order.tla` | Several requests at once that change the hidden names of removed files over NFS, beside a stat: no file is lost, each name and each link count is right, with one order for the mount | 419 |
| `formal/overflow_ids.tla` | The ids by which a stat shows the owners that an idmapped SOURCE does not map, which change with no request and may come back: no answer has an owner from before its request, and the kernel keeps none (row F4281) | 283 |
| `formal/kcache.tla` | The kernel's dentry, negative dentry and attribute caches between a client and dcfs: what the kernel serves with no request is what the backing holds, with dcfs's drops for six client behaviours, each red without its fix (step 12.20a) | 629 |
| `formal/spinup.tla` | The backing disk's spindle under dcfs's protocol, counting spin-ups (step 25.28g) | 417 |
| `formal/flight_recorder.tla` | The flight recorder's capture channel from a guest to the host | 366 |
| `formal/MClitmus.tla` | Ferrite-style litmus programs run through dcfs under three backing crash regimes (`seq`, `metaprefix`, `ext4`) | 111 |

The protocol-level models (`dcfs`, `reval`, `lifetime`, `ident`,
`durability`, `cachefs_wal`, `instance`, `subvol_pins`, `listing`, `kcache`,
`spinup`;
`MClitmus` is a litmus harness over `dcfs`) are small relative to the code:
the model of the protocol is one directory, two names, a handful of requests.
`formal/README.md` has a section for each ("Modules", and one per model),
and `formal/` still holds two README files about process models
(`README-foreman*.md`) that this document does not describe.

**Properties checked** (names are the TLA+ definitions in the `.cfg` files):

- `dcfs.tla` invariants: `TypeOK`, `CacheNeverWrong`, `CompleteNeverHides`,
  `ServedFromCacheIsCurrent`, `TriState`, `CrashSafe`, `CrashRefines`,
  `DurableSetSound`, `CleanMeansNoWriterRow`, `GuardsBalanced`,
  `RecoveryIdempotent`, `InterruptBound`, `NeverEintr`. Action
  properties: `EffectAtSyscall`, `BackingAtSyscall`, `CacheLearnsAtCommit`,
  `ReplyObservable` (what each request replies, in SibylFS's call, effect,
  return terms: a mutation's effect is its backing syscall and nothing else;
  an answer is one the backing gave at some instant between arrival and reply;
  `EAGAIN`/`EINTR` only from a request whose syscall did not succeed),
  `QuietStepsUncounted`, `InterruptActedOn`. Temporal: `RecoveryTerminates`,
  `InterruptedReplies`. Born-dirty and file extensions add `BornDirty`,
  `LostRowProbed`, `DirtyBeforeChange`, `ClearOnlyAfterSync`,
  `RecoveryForgetsDirty`, `FileExact`.
- `reval.tla`: an open succeeds exactly when the backing would allow it at
  that moment; nothing dcfs holds grants more than the backing would (an open
  descriptor keeps the rights it was granted, as in POSIX); every write has a
  descriptor that can carry it (13 invariants besides `TypeOK`, one temporal
  property `CachedDecisionsConverge`).
- `reval_exec.tla`: an exec is refused if a program can write the file all the
  while, and not if none can at any time; dcfs's question fails no open for
  writing; what runs is written only by one whose OPEN dcfs handled after
  its answer (4 invariants besides `ExecTypeOK`).
- `lifetime.tla`: a nodeid the kernel holds resolves to the object it was
  handed out for; a row or removed record goes only when nothing references it;
  dcfs's lookup count is the kernel's; after a crash the start sweeps every
  unnamed row (12 invariants besides `TypeOK`).
- `ident.tla`: one `(nodeid, generation)` never stands for two objects; a handle
  reaches its object or `ESTALE`, never another object and never `EIO`; a row
  whose object is gone is caught at every entry point (7 invariants besides
  `TypeOK`).
- `durability.tla`: `FailureKnown`, `BoundAtRequestEnd`,
  `LostOnlySinceSync`, `FsyncedDurable`, each with no exception for a
  failed fsync of the WAL, which ends the run (step 25.28d).

`CrashRefines` is a crash-refinement check in the style of Yggdrasil
(`formal/README.md`, "Properties"). A refinement mapping from the whole
protocol to an ideal filesystem specification (step 12.16) is **not** built.
The other models state their own properties in `formal/README.md`.

### Configurations and state counts

`formal/` holds 169 top-level `.cfg` configurations, 248 known-bug and 40
limitation configurations on 2026-12-19. Each Bazel test under `//formal` is
one TLC run; the tier is the TLC resource class its `tlc_test` declares
(`third_party/tlaplus/tlc.bzl`). The state counts, the bounds and the time of
each configuration are in `formal/README.md`, "Configurations" and in the
section of each model, and are not repeated here: they are hand-edited tables
from runs of different dates (step 12.27 item 9 plans to generate them), the
tables disagree with each other in places, and the figures that were copied
here went stale. Treat the counts as evidence of scale, not as a checked
artifact. The main configurations, by what they bound:

| Configuration | Bounds |
|---|---|
| `MC_small` | 2 names, 2 slots, 2 mutations, 1 crash, kernel lock, all request kinds (medium) |
| `MC_recovery` | 1 name, 1 slot, 2 mutations, 2 crashes (one during recovery) (medium) |
| `MC_liveness` | as small with 1 slot; `RecoveryTerminates` (medium) |
| `MC_large` | 3 mutations, 2 crashes, `ReplyObservable` (large) |
| `MC_nolock` | as small without the kernel's directory lock (large) |
| `MC_nolock_small` | no lock, no crash, the five guard-relevant request kinds (medium) |
| `MC_interrupt*` | `Interrupts`, 1 mutation; later mutation; without the lock; liveness (medium and large) |
| `MC_atime*`, `MC_borndirty*` | the file F; born-dirty create |
| `MC_crash_ext4`, `MC_crash_metaprefix` | weaker backing crash regimes |
| `MC_litmus_*`, `no_stronger/*` | fixed fsync/replace/create programs (small) |
| `MC_reval*`, `MC_lifetime*`, `MC_ident*`, `MC_durability*`, `MC_cachefs_wal*`, `MC_instance*`, `MC_kcache*`, `MC_spinup*` | the other models |

Search depth is not recorded in the README or the build files; only distinct
states and elapsed time are. Bounds are small by necessity (every configuration
is an exhaustive search of its bounded space): the guarantee is "no violation
within these bounds", not for any number of names, mutations or crashes. The
`View` in `MC.tla` merges database states a crash may leave when recovery would
make the same cache of them; its soundness was itself checked (step 23.8b found
it was not a congruence for the file extension, and `formal/view_bisect` plus
manual targets bisect it by comparing state counts at one and four
workers). Liveness is checked without the `View`, because merging states can
hide or invent cycles.

Four configurations leave out the `CacheDurable` step to save states
(`MC_large`, `MC_nolock`, `MC_interrupt_nolock`, `MC_interrupt_muts2`) on an
argument recorded in `MC.tla` (`NoCacheDurable`). Step 12.27 item 10 plans a
parser-based test that checks the argument and fails closed; today it is
argued, not checked.

### The models check themselves

- **Known bugs.** `formal/known_bugs/` holds the variant modules and
  configurations (198 and 248 on 2026-12-19). Each puts back one real or
  historical bug behind a `Bug*` constant that is `FALSE` in the real
  configurations, and its test (named `known_bug_*`) passes only if TLC reports
  the exact expected violation.
  Sources are the audits (crash F1 and F3, tri-state F1 and F4), gaps the model
  itself found (a sync point clearing the dirty rows of mutations in flight;
  Readdirplus listing after a suspension point; Rename trusting a source
  resolved before its phase 1), and bugs of Phases 12, 22 and 23 (identity
  checks, nodeid reuse, interruption points, born-dirty rows, access times).
  If a property stopped biting, its known-bug test would stop failing and
  the suite would go red.
- **Premises.** The `premise_*` targets check each property alone on a variant,
  so that every property is shown to bite in isolation
  (`formal/README.md`, "Premises: every property bites").
- **Limitations.** `formal/limitations/` pins what the design does not
  guarantee, each as a configuration whose counterexample is expected
  (`formal/limitations/`): the access time of a directory is the cache's; a
  power loss while a file is open may leave its atime behind; a cache wipe or a
  power loss that rolls back recent rows loses the handles of objects that still
  exist (`ESTALE`, never another object); a filesystem with neither generations
  nor birth times can take a recovered row over for a recycled inode;
  out-of-band changes (the revalidation model shows the cached mode and cached
  directory answers do not survive them); and, for fsync, what the backing does
  not guarantee. These are statements of what to expect, not open bugs.
- **Reachability.** `small_test` (large),
  `nolock_small_test` and `rename_nolock_test` (medium)
  compare TLC's `-coverage` report with committed reports in
  `formal/coverage/` and fail if an action that was taken no longer is. The
  `interrupt_reach_<pc>_test` targets show that each interruption point is
  reached by an interrupted request.
- **Mutation testing of the model** (step 12.13; see
  [Mutation testing](#mutation-testing)).

### Findings of the model

Writing the model exposed three gaps that today's single thread and the kernel's
per-directory lock kept unreachable, all fixed (plan step R4) and each now a
known-bug variant: `sync_during_mutation`, `readdirplus_unlocked`,
`rename_stale_source`. The lifetime model found four more, and these were
reachable by today's single-threaded code: a stub's nodeid handed out again; a
removed object's row surviving a crash between an unlink's syscall and phase 3;
a `DESTROY` with an unlinked file open for reading (all three fixed in step
12.4b); and a crash during the start's probe (fixed in 12.6b). The directory
`formal/findings/` no longer exists (removed with 12.6b); `formal/README.md`,
"Findings", lists them. The model found real bugs, in the code's behaviour under
crashes as well as in its concurrency rules.

### Trace validation: does the code do what the model says?

The model describes the code as it is (not as `docs/design.md` intends), so the
converse needs checking. Every step of the protocol the model has (a mutation's
phase 1, its syscall and its phase 3, a fill's read and commit, an answer served
from the cache, a sync point, a crash, recovery, shutdown) is reported through
`Context::events` (`dcfs/protocol_events.h`), a no-op in production. Testonly
builds link a recorder (`dcfs/testonly/trace_recorder.cc`,
`//dcfs:main_static_traced`) that writes each step as a line of that directory's
trace together with the cached state after it. `formal/Trace.tla` takes one
model step per event and requires the model's state to match the recorded one;
TLC must find a behaviour of the model that matches the whole trace. A step the
model forbids fails the trace. Validators exist for the directory model
(`Trace.tla`), `reval`, `lifetime` and `ident` (`RevalTrace.tla`,
`LifetimeTrace.tla`, `IdentTrace.tla`). The `reval`, `lifetime` and `ident`
validators run only on forged-request harness traces, never on guest traces; the
file part of `dcfs.tla` (access times, step 23.8, and born-dirty file rows, step
23.11) has no trace validation (waiting on step 12.11b; `formal/README.md`,
"Trace validation of files").

Trace validation is enforced in CI, in these test targets (step 12.2 and its
follow-ups, `formal/README.md`, "Trace validation"; the count is the query in
[How to check these claims yourself](#how-to-check-these-claims-yourself)):

- Log tests over hand-written trace logs (`formal/trace_tests/`, small
  tier, host only), including deliberate violations that must be rejected.
- `dir_cache_fs_trace_{a,b,c}_test` (medium): the forged-request harness
  run through the recorder without the kernel lock, producing the
  interleavings coroutines will, validated against the model without the lock
  assumption.
- The `trace_fault_<fault>_test` targets (medium): the code is deliberately
  corrupted at link time (a phase 1 that skips marking a name unknown, a syscall
  before phase 1, phase 3 before the syscall, a snapshot after `syncfs`, a
  swallowed syscall error, an ignored interruption point) and validation must
  reject the trace.
- `trace_crash_during_recovery_test` and the guest tests
  (`trace_{crash,power,rename,create}_test`): the unchanged crash,
  power-loss, rename and create guest scripts run on the traced build with
  the kernel lock, and their root traces are validated.

Validation found places where the code is more conservative than the model
(recovery forgot more than the model's), now reflected in the model.
Limits (`formal/README.md`, "Trace validation"): a syscall failure other than
`EEXIST`/`ENOENT` ends the trace (a declared cut). Verification of other
inodes and a child row recorded while a mutation overlaps are steps the model
forbids, so a trace that hit them would be rejected (a false alarm), not cut;
no trace has. Three model
actions are never taken by any trace (`UnlinkFailed`, `RenameFailed`,
`RenameFailed2`); the guests' recorder does not write file traces for `reval`;
`MClitmus` and `durability` have no trace validator. A step the model does not
have (link, cross-directory rename, out-of-band change) ends that
directory's trace where it happens, and only such steps may.

### What the model does NOT cover

From `formal/README.md`, "What is modelled, and what is not":

- **One directory.** Only D's records are tracked. Child objects' attributes,
  xattr values, symlink targets, hard links, links and renames across
  directories, `RENAME_EXCHANGE`/`NOREPLACE` and the non-root `ParentOf` are
  out. The model therefore could not have found the stale-resolve gap
  `RemoveChild` had (review of R4, finding 2: found by reading). The kernel's
  lock on the parent closes it, and the invariant checker's
  `no-phase-1-refusal` fails any test in which it could open.
- **Writable opens.** `open_for_write`, the last release that records
  attributes, and the sync point keeping the dirty row of an inode open for
  writing are not modelled: modelling them needs a second inode and multiplies
  every crash-state set. `dir_cache_fs_test` and `metadata_cache_test` check
  the release during a sync point's `syncfs` and the writable create's window;
  the runtime checker's `writable-open` rule and `crash_test` cover the rest.
- **Failures.** Failed cache writes (every `Commit` succeeds; step 11.4's
  `CreatedButNotCompleted` ends a trace), `ESTALE` handling and
  `InvalidateInode`, open-by-handle failures, and a `syncfs` that succeeds
  without making anything durable.
- **Out-of-band changes**, `ReconcileAttrs`, refused boundaries.
- **Time.** The periodic sync's timing (any request may be a sync point at any
  time); the durability model has the clock.
- **Concurrency is modelled; threads are not.** Requests interleave at every
  backing syscall as they will under coroutines; the real daemon is
  single-threaded and the kernel serialises each directory. A claim about
  real parallelism rests on the model alone.
- **The backing filesystem is a model.** Its crash behaviour is one of three
  regimes (`seq`: a prefix of operations, more than real journals allow;
  `metaprefix`; `ext4`: reorderings), checked against real ext4, xfs and btrfs
  only through the ACE and power-cut tests
  ([Crash testing](#crash-and-fault-testing))
  and the litmus tests.
- **The kernel.** The FUSE client's caching, entry and attribute timeouts and
  invalidation are outside the directory model; `kcache.tla` models them
  apart (step 12.20a, "The kernel cache model" in `formal/README.md`). So is
  the code itself: TLA+ checks the model, and the code is
  tied to it only through trace validation, which covers the traces tests
  produce.
- **No refinement mapping.** There is no proof that the whole system refines
  an ideal filesystem; `CrashRefines` is a per-crash check, and step 12.16
  (an ideal-filesystem specification, to be verified against SibylFS) is
  row F4111.
- **Bounds.** Everything is within small bounds (2 names, 1 to 3 mutations,
  1 to 2 crashes).
- **Model-code name agreement** is checked in part (step 12.27 item 7). The
  model's action and program-counter names are tied to the code by trace
  validation (a renamed action fails a trace test) and by `interrupt_reach_*`,
  and a code name that a model cites must exist.

### Planned: unit tests of the specification (step 12.27)

Items 1 to 3 (constants, frames, orphaned properties) and 7 (names agree with
the code) are done; the others are row F4114
(`docs/plan/phases/12-formal-model-and-trace-validation.md`, 12.27):
every `.cfg` assigns every `CONSTANT` (this would have caught 22.5's
configurations lacking `LongNames`); frame completeness (every action primes
or lists `UNCHANGED` for every variable); no orphaned properties; vacuity
checks for `P => Q` properties; spec mutation testing as a test; every
disjunct reachable; model-code name agreement; symmetry soundness (after step
12.26); state counts generated from the last run; the `CacheDurable`
soundness check above. Other formal steps that are not done: 12.16 (ideal
filesystem, row F4111), 12.19 (no-stronger-than pinned non-guarantees for every
operation, row F4112), 12.21 (a register of environment assumptions and an
abstraction map, row F4030), 12.26 item 1 (symmetry).

## Differential testing and conformance

The specification is the backing filesystem, so the strongest tests run the
same operations with and without dcfs and compare.

**Native differential tests.** Most e2e tests check results "both through the
mount and directly on the backing filesystem" (`docs/design.md`, "End-to-end
suites and what each proves"); the ones named below run the same operation
on a directory dcfs never touches. `names_test` and `names_random_test` compare
trees byte for byte; `credentials_test` runs two unprivileged users and
compares ownership, setgid inheritance, ACL behaviour and the setuid/setgid
bits left by writes with the backing's answers, warm and after dropping the
kernel's caches; `atime_test` requires `stat` through dcfs to report exactly
the backing's access time; `copy_test` checks that `copy_file_range` shares
extents on btrfs and xfs as natively; `enospc_*` that a full backing
filesystem gives the backing's errors.

**pjdfstest** (`docs/conformance.md`). Pinned at commit `85a8aea9`
(`@fsgauntlet//third_party/pjdfstest:README.md`). All 238 files, 8,827 checks,
in five shards (`rename`, `rename2`, `chown`, `rest`, `rest2`), run twice per
filesystem: through dcfs and directly on the same filesystem. Both runs must
fail exactly the checks listed for the filesystem
(`@fsgauntlet//test/qemu:guest/pjdfstest.<fs>.backing_failures`): 28 on ext4, 30
on xfs and 32 on btrfs (pjdfstest TODOs for documented Linux behaviour). Medium
tier since F304 (122 to 213 s a shard on QEMU, four tests at a time), so in
presubmit; the `chown` shards run on UML with time travel; the xfs and btrfs
QEMU shards are skipped in CI on runners without KVM.

**SibylFS** (step 12.18b, `docs/conformance.md`, "SibylFS, a second oracle").
pjdfstest checks single calls; SibylFS, the 2015 executable POSIX specification,
judges whole sequences of calls with several processes and users. dcfs runs it
differentially: each script runs once in a directory of the dcfs mount and once
on the backing filesystem, the checker judges both traces, and the test fails
only for a script the model allows on the backing and rejects through dcfs.
Measured on 2026-10-17: all 21,018 generated scripts on ext4 get the same
verdict through dcfs as on the backing (17,178 allowed on both); the model
itself rejects 18% on the backing (the 2015 model and today's kernel disagree),
which is why only differences count. The hand-written scripts per filesystem
are in CI tiers; a 1/40 sample runs (`sibylfs_sample_test`); the full run is 16
`manual` guests (`sibylfs_full_test`), not in CI. One divergence is listed
(`sibylfs.ext4.expected_divergences`): `lseek(dirfd, 0, SEEK_END)` answers
`EOVERFLOW` on ext4 (`ext4_dir_llseek`, `fs/ext4/dir.c:413 (Linux v7.3-rc7)`)
but the kernel's FUSE client (`generic_file_llseek`, `fs/fuse/dir.c:2439 (Linux
v7.3-rc7)`) answers a directory's `llseek` itself.

**xfstests** (step 17.1, `test/qemu/README.md`, "xfstests (Phase 17)"). The
generic tests of group `auto` run through dcfs on ext4, xfs and btrfs (23
`enormous` shards per filesystem, in the separate `xfstests` CI job), against
lists of the filesystem: expected failures with reasons (5 on ext4, 4 on xfs, 5
on btrfs in `test/qemu/guest/xfstests.<fs>.expected_failures`; the reasons name
the README sentence that documents the behaviour where there is one), about
549 "not run" tests with xfstests' own reasons (most need a block device or
features FUSE does not have), and 4 excluded (and 1 more on btrfs) plus 40
slow tests. The gate fails on an unlisted failure; on a listed test
that passes, does not run or times out; on a "not run" test not on the list
or with a changed reason (so a broken probe cannot hide a test); and when fewer
than an eighth of the tests ran. The slow shards (`manual`) and native
(without dcfs) shards (`manual`) are for the weekly run the plan names
(step 17.3) but no CI job runs them yet. The ordinary shards run weekly under
ASan and UBSan on each backing filesystem (`xfstests-sanitizers-weekly`).
**Not run:** tests needing a raw block device.

**SQLite's own test suite** (row F360,
`docs/plan/notes/sqlite-testfixture-design-2026-10-31.md`). Pinned SQLite
3.53.4 (`@sqlite_src`) built with hermetic Tcl 8.6.18 (`@tcl`) into
`//test/qemu:sqlite_rootfs` (`//test/qemu:sqlite_rootfs_test` enforces the
complete strace partition: 877 files issuing real filesystem calls in
`test/qemu/guest/sqlite_groups.txt`, 313 excluded in
`test/qemu/guest/sqlite_excluded.txt`). Each test runs natively on the backing
disk and through dcfs in one guest; `test/qemu/guest/sqlite_verdict.h` requires
matching test counts, failed-name sets, exit status and an empty daemon error
log. On ext4, `//test/qemu:sqlite_guest_test` runs 23 fast files on presubmit
(3 shards, `moderate`) and `//test/qemu:sqlite_guest_nightly_test` runs 52
heavier/distinct-filesystem files at night in `//test/qemu:daily_manual_tests`
(28 shards, `eternal`, `UNMEASURED` because `savepoint6.test` alone reached
1904.4 s). On xfs and btrfs, the same binary and runner select per-backing
subsets via `statfs(2)` on `TEST_TMPDIR` and run nightly in
`//test/qemu:daily_manual_tests`: `//test/qemu:sqlite_guest_nightly_test_xfs`
(25 files, 4 shards, `long`, ~7.8 shard-min/night) targets XFS speculative
preallocation, `fallocate`/`CHUNK_SIZE`/sparse B+tree extents, 64-bit AG
`(st_dev, st_ino)`/`XfsGeneration`, passthrough `mmap`+`ftruncate`,
`SyncScheme::kEachObjectAndAsk` and directory unlink;
`//test/qemu:sqlite_guest_nightly_test_btrfs` (28 files, 5 shards, `long`,
~9.4 shard-min/night) targets btrfs CoW WAL overwrites/checkpoints and
`SyncScheme::kOneCommit`, CoW `fallocate`/inline-extent promotion/`ftruncate`,
64-bit objectids/`BTRFS_IOC_GET_SUBVOL_INFO` and CoW passthrough
`mmap`+`ftruncate`. Probed once across all 71 non-slowest ext4 files on both
xfs and btrfs (142 runs, 2026-12-29): 0 native-vs-dcfs differences.
**Coverage (measured 2026-12-29):** `bazel coverage` of
`//test/qemu:sqlite_guest_test` reaches 6,486/19,727 lines (32.88%) and
2,591/11,746 branches (22.06%) across 51 `dcfs/*.cc` files, adding 0 lines and
0 branches not already hit by the existing small+medium suite
(`dcfs/coverage_baseline.txt`: 99.19% lines, 95.18% branches); its value is as
a differential oracle over SQLite's syscall interleavings rather than unvisited
`dcfs/*.cc` lines. **Not run:** 5 files failing identically on native and dcfs
under guest root (`CAP_DAC_OVERRIDE`: `wal2`, `oserror`, `pager1`, `misc7`,
`readonly`), 3 failing identically under 192 MiB RAM (`securedel2`, `sort2`,
`sort3`), 5 slower files without nightly margin (`walcrash3`, `corruptC`,
`fuzz`, `fuzz3`, `vacuum3`), and ~780 SQL-engine files repeating routine
journal I/O.

**Kernel facts** (`test/qemu/guest/kernel_facts_*_test.cc`, `manual`, each on
ext4, xfs or btrfs as its name says, and on every kernel series built here:
`NAME` on the 6.18 default and `NAME_latest`; `kernel_facts.bzl`).
Each pins a fact about the kernel that dcfs relies on, with its kernel citation
([how to cite the
kernel](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/style/kernel-citation-form.md)),
and fails when the kernel stops doing it. The facts include `O_DIRECT` through
passthrough, inotify, the rules dcfs's own removal of setuid, setgid and file
capabilities follows (step 17.2e: whom a write, truncate, fallocate,
copy_file_range or chown clears them for, natively; a chmod of the setid bits
keeping the access ACL; the user namespace check; what `/proc` lets dcfs read),
btrfs commits, direct I/O and subvolumes, the mount root's lookup, `open_tree`
clones, `FITRIM` and the labels, and what a write does while the kernel's
allocations fail (`failslab`). An `O_DIRECT` open of a FUSE passthrough file is
an `O_DIRECT` open of the backing file
(`fs/fuse/passthrough.c:fuse_passthrough_open`,
`fs/backing-file.c:backing_file_open`, Linux v7.3-rc7), `F_SETFL` clearing it
leaves the backing file direct, and inotify sees changes made through the mount,
a passthrough write raises `IN_MODIFY` on both, a backing change raises no event
on the mount. Each runs the same steps natively and through dcfs and compares.
The tests run in the default gate (russ, 2026-12-21), on pinned kernels, so a
result is cached until a test, a helper, dcfs code or a kernel changes; the
weekly `noisy` job runs them again with `DCFS_NOISY=1`, where a test failure
exits 0 as a finding (`//tools:ci_noisy`). The `latest` series is a pinned
release too (bedrock's `MODULE.bazel`, `linux_latest_tarball`): a newer kernel
arrives by a bump of that pin, which reruns every one of them.
`tools/kernel_bugs/` holds two standalone reproducers of Linux bugs the suite
found (btrfs failed inode read, ext4 casefold tune), each with no dcfs in it.

The btrfs commit facts (`test/qemu/guest/kernel_facts_btrfs_commit_test.cc`,
four tests, a btrfs of their own with no dcfs mounted) pin what a process can
wait on for a btrfs transaction commit: `BTRFS_IOC_WAIT_SYNC` of the running
transaction's id returns at the natural commit, `WAIT_SYNC` of 0 does not wait
for a running transaction, and no capability is needed
(`docs/plan/notes/F1287-events.md`).

The mount root's lookup and the RELEASEs
(`test/qemu/guest/kernel_facts_fuse_test.cc`, three tests, a dcfs mount
on ext4, `manual`, weekly in the `noisy` job's ext4 shard) pin that
opening a directory by a file handle after a daemon restart makes the kernel
send LOOKUP of the directory's `.` and of its `..` (the root), and that the
kernel then never forgets the root while mounted: `lookup_nodes` stays at 1
after every descriptor is closed and `drop_caches` 2 has run, and is 0 only
once the filesystem is unmounted. The control, a plain `stat`, ends at 0.
The third test pins that `ended.RELEASE` equals `ok.OPEN` plus `ok.CREATE`
and `ended.RELEASEDIR` equals `ok.OPENDIR`: a refused open sends no release,
and no input makes the kernel fail an open the daemon granted (an OK
CREATE of no regular file would be dropped with no release,
`fs/fuse/dir.c:fuse_create_open`, Linux v7.3-rc7; dcfs creates regular
files).

## Crash and fault testing

Every item here runs in a guest. The oracle is nearly always the same: after
the event and a restart, everything dcfs serves must match the backing
filesystem, no data may be lost that the backing kept, and the checking build
must not have aborted.

| Regime | What it does | Targets |
|---|---|---|
| `crash_test` | `SIGKILL` of the daemon with passthrough writes unflushed; after restart sizes and mtimes match the backing files | 3 (per fs) |
| `power_test` | The state a power loss leaves, made deterministically: mutate, kill, undo each mutation on the backing, restart. Recovery must warn and every touched entry show the backing's truth; with recovery off the checks fail | 3 |
| `fault_write_test`, `fault_lookup_test` | Read and write errors on the backing disk or the cache disk through dm-flakey and dm-error; the error reaches the caller, phase 1 failure means no backing change, the dirty set survives a failed clear | 3 + 3 |
| `fault_recover_test` | Four failure modes (five on ext4) over every operation class: the error returns, the cache never says the operation was done, after recovery the same operation works | 3 (+1 unpinned btrfs) |
| `fault_shutdown_test` | An instant crash of the backing (`FS_IOC_SHUTDOWN` on ext4 and xfs, a dead disk on btrfs) under a running daemon | 3 |
| `fault_power_test`, `fault_power_kill_test` | Both disks drop writes at one instant, placed in a create's phases, in a sync point with `fsfreeze`, with atime and born-dirty scenarios; the kill variant has the host kill QEMU at the cut and a second boot check. The kill-mode cut keeps what was synced and loses the rest (self-checked) | 3 + 3 |
| `power_cut_pairs_test` | Both disks recorded on dm-log-writes, with the block layer's events of both in one sequence. At every completed FLUSH and FUA write of a workload the states that a cut may leave of the two disks at that instant are rebuilt (writes lost, reordered and torn: all combinations, or fixed groups when there are many); dcfs started over each must serve what the source recovered. Self-checked: a cache ahead of its source is seen. The workloads: changes on both sides of a sync point, a write while one runs, each change with the source committed and the cache not, an orderly stop, a second cut during the recovery from the first and the sync point after it, a program's fsync of a file and of a directory (what was synced must be there), a read that moves an access time (dcfs may show the older one only until the cache's disk has the open's mark, and until the next open and close), and stores through a mapping on both sides of a sync point. Without the mend of row F3233 it fails on ext4 | 3 |
| `fault_freeze_test_<fs>_uml` | What blocks and what does not on a frozen backing in two UML time-travel boots | 3 |
| `enospc_backing_test`, `enospc_cache_test` | Out of space on the backing or the cache filesystem at each phase | 3 + 1 |
| ACE-style sequences | Bounded exhaustive sequences of operations and persistence points, then a cut: `fault_ace_test_<fs>` (270 sequences on ext4, 60 each on xfs and btrfs). Oracles: the served tree equals the backing, and the backing holds exactly what it held at the persistence point. A test with no persistence point shows that the check can fail | 4 |
| Mixed-fault sequences (26.14e) | `fault_ace_mixed_test_<fs>_uml`: two UML time-travel boots of 22 fixed sequences of an operation plus three events (crash, cut ahead, cut behind, failed phase 3, lookup, listing, sync, handle, drop-ahead). The identity oracle requires every pre-crash handle to open the same object or fail `ESTALE`. `fault_ace_mixed_long_test_<fs>_uml` (120 seeded sequences, `manual`) runs weekly on UML with the run number as seed | 3 + 3 |
| `sqlite_durability_test` | The cache database on dm-log-writes: replays of every FLUSH prefix, write subsets that keep every FUA write, torn multi-block writes and forged WAL files; recovery must match the model's abstraction (a normal commit may be lost, a synced one may not, survivors are a prefix) on ext4, xfs and btrfs | 3 (+1 short) |
| Fault sweep by call site (26.6) | `//dcfs:dir_cache_fs_fault_sites_test`: one short workload per operation type is run once recording the backing call sites it reaches, then again for each site with its first call failed (`EIO` always, and each errno the code branches on there), followed by the invariant checks, an unclean `Startup` and the checks again. `//dcfs:dir_cache_fs_fault_sites_nfs_test`: the same of the removals of a source on NFS, each step of a SQLite statement among the calls, and a site for each path of functions to a call; each file that a program has open is still served | 9 tests |
| Crash during recovery | `dir_cache_fs_crash_during_recovery_test` plus its trace-validated variant | 2 |
| Stress | `fsstress` and `fsx` from a pinned xfstests, tree digested right after, after `drop_caches`, after a restart, each compared with the backing; the checking daemon aborts on a broken invariant. `stress_short_test` (medium), `stress_long_test` (large, fixed seeds), `stress_random_test` (`manual`, fixed seeds, in the daily run) | 3 + 3 + 3 |
| `fsck.dcfs` | Cache database checks, tested through the unit harness (with `--wrap` fakes of `fork`, `flock` and others) and the guests | `//dcfs:fsck_test` |
| `fsck.dcfs --with-source` | The cache against its source: no difference after ordinary use, and each kind of difference planted behind dcfs, on every supported filesystem; and each call it makes failing in turn, which gives no false difference and deletes no row of an object that is there (btrfs) | `//test/qemu:fsck_source_test_ext4`, `_xfs`, `_btrfs`, `//test/qemu:fsck_source_fault_test` |

Honest bounds. A guest's page cache survives anything short of a reboot, so
`power_test` constructs the aftermath of a power loss instead of causing one;
the cuts that do cause one are dm-flakey drops, the QEMU kill, which loses what
the guest's block layer had not flushed, and the states rebuilt from a record of
the disks, with writes reordered and torn: of the cache's disk in
`sqlite_durability_test`, and of both disks in `power_cut_pairs_test`, whose
workloads are short. The cut points of the first two are placed deliberately,
not found by search; the third cuts at each FLUSH and FUA write. The ACE
sequences are bounded (length of two or three operations). Crash-consistency of
the backing filesystem itself (ext4's behaviour on an fsync of a directory
alone, found by 11.2's ACE tests) is characterised, not assumed away
(`docs/design.md`, "Assumptions"; the litmus tests). The weekly `noisy` job is
the only place races between the daemon and the kernel's writeback, on a second
vCPU, are sought, and, as its own comments say, it had not yet run when its time
estimates were written.

## Cancellation and interruption

The rule
[requests are cancellable](/docs/rules/style/requests-cancellable.md)
requires any operation that can take more than about 100 ms on a
slow backing to check for interruption at points just before a backing syscall
and never between a mutation's syscall and its phase 3, and to have a
cancellation test. Built in Phase 22 (merged 2026-10-08; interruption points
and the model's `InterruptBound`, step 22.5, 2026-10-18). Evidence:

- **Unit harness** (`dcfs/dir_cache_fs_*test.cc`, forged requests): the tests
  named `*Interrupt*` (an interrupted lookup is answered; an interrupted
  listing keeps what it probed; one that is interrupted at each request comes to
  its end; a forged `FUSE_INTERRUPT` read by the real
  `SessionLoop`), and `InterruptedChangeTest.IsCarriedOutThoughInterrupted`,
  parameterised over the changes, each of which must happen and reply success.
- **Interrupt sweep** (`//dcfs:dir_cache_fs_interrupt_sweep_test`): each
  scenario is interrupted at every backing call. It must reply its own answer,
  a listing with at least one name, never `EINTR`, and the calls after the
  interrupt must stay within the request kind's run, mirroring the model's
  `InterruptBound`.
- **Guest** (`cancel_test_uml`, small, UML with `time_travel = "ext"`, on a
  dm-delay backing): an interrupted or killed `ls` of a cold 20,000-entry
  directory does under a quarter of the reads the full listing does (about 1389
  reads, which disabling the interruption points reproduces), no request
  replies `EINTR`, the daemon keeps serving, and the later full listing equals
  the backing's. Two boots print the same counts and request stream
  (`uml_boots = 2`), and the counts and the run's disk requests (by disk and
  kind: requests and bytes) are asserted exactly, per build (plain, asan, ubsan,
  coverage),
  against `test/qemu/guest/cancel.expected`. `cancel_inventory_test` prints the
  time of each request path, which two boots must also print alike and which is
  asserted the same way against `guest/cancel_inventory.expected`. A change of
  dcfs's I/O reddens them on purpose; the failure prints the lines to paste. A
  value that grows needs a `Weakens:` trailer (`test/qemu/README.md`, "Expected
  numbers").
- **Model:** the `interrupt_*` configurations, `InterruptBound`,
  `InterruptedReplies`, `InterruptActedOn`, `NeverEintr`, `GuardsBalanced`,
  and the known-bug variants `interrupt_after_syscall`, `interrupt_undo`,
  `interrupt_leaks_guard`, `interrupt_ignored`, `interrupt_not_replied`,
  `interrupted_listing_goes_on`; the trace-fault build
  `interruption_point_ignored`.

Limits: kernel-blocked syscalls are uninterruptible until coroutines or
io_uring (documented, `docs/plan/README.md` row 22). `cancel_test`'s verdict is
a count of backing reads, under the virtual clock.

## Sanitizers

`--config=asan` (AddressSanitizer, `-O1`) and `--config=ubsan` (undefined
behaviour with `-fsanitize=vptr` and `-fno-sanitize-recover=all`) are defined in
`.bazelrc`, and each runs the whole suite, every tier, in three shards in its
own CI job (`asan`, `ubsan`), minus the tests that move to the weekly
`sanitizers-weekly` job (`idle_long_test`, pjdfstest, `bench_full_test`); the
weekly `noisy` job also runs three ASan shards, but only of the small and medium
tiers (three runs each). Both sanitizers have a self-check that the sanitized
build reports and dies (`//dcfs:asan_runtime_test`, `//dcfs:ubsan_runtime_test`;
the vptr check once failed to die until `-fsanitize=vptr` was named) and a check
that the guest's command line says which sanitizer ran
(`//dcfs:sanitizer_cmdline_test`), which leaves those runs out of the budgets.
The xfstests shards run under both, weekly, on each backing filesystem
(`xfstests-sanitizers-weekly`; the guests are glibc throughout).
MemorySanitizer (`--config=msan`) finds a read of memory nothing initialised:
the guest's own tests under it, with an instrumented libc++ built from
llvm-project's source (`third_party/libcxx_msan/README.md`), and the syscall
layer saying what the kernel wrote through the calls MSan does not intercept
(`bedrock/msan.h`). Its reports are not
symbolized in the guest (no `llvm-symbolizer` there): they name module and
offset, which the host symbolizes against the binary the build made.
The image's copy of a program has no debug sections (the BUILD rules that
stage it strip them; the guest reads none): the host symbolizes an offset
against the binary the copy was made from, which has them and the same build
ID, and file and line come from there. For the daemon that is
`//test/qemu:guest_main_static_unstripped`, and for the
sanitized daemon of `:initramfs_sanitized` (the one ASan guest the plain gate
runs) `//test/qemu:guest_main_static_sanitized_unstripped`
(`guest_image_symbols_test` and `guest_image_symbols_sanitized_test`).
ThreadSanitizer (`--config=tsan`) finds a data race between threads and locks
taken in opposite orders. A report ends the process, so the test fails
(`//dcfs:tsan_runtime_test` plants a race). CI runs every tier under it weekly
(`sanitizers-weekly`), no oftener while the daemon has one thread.

- A forked child would have a second thread, ThreadSanitizer's own, with which
  it can enter no user namespace; `bedrock/tsan_fork.cc` ends that thread.
- A signal's handler runs late, so a test that needs it to run inside the call
  it interrupts is left out (`HANDLER_AT_ONCE_COMPATIBLE`,
  `test/qemu/host_only.bzl`).
- A test that would need an hour's limit is left out, as are the exhaustive
  tests of the SQL (`SHORT_OF_TSAN_COMPATIBLE`, in the same file).
- `memory_test` is left out: its claims are about the daemon's memory, which
  holds ThreadSanitizer's shadow there.
- It knows system calls through libc. It does not see what the kernel does for
  an io_uring, neither the memory it writes nor the order that gives two
  threads.
- A host test on BuildBuddy may end before `main` with "encountered an
  incompatible memory layout": some executors randomize addresses too much. Run
  that test again with `--strategy=TestRunner=local`. A guest test does not end
  so: its programs on the host are built without ThreadSanitizer
  (`host_sh_launcher_of_a_test`, `test/qemu/BUILD.bazel`).

Valgrind is not used.

## Coverage

`bazel coverage` builds our code (`dcfs/`, `bench/`, `tools/`; not tests, not
external code) with clang's source-based coverage and collects the profiles
from the guests (`test/qemu/README.md`, "Coverage"; `docs/coverage.md`).
Profiles are written in continuous mode so that a daemon killed mid-exit still
leaves a complete profile, and counters are atomic.

**The gate** (`//tools:coverage_gate_tool`, CI job `coverage`): line and branch
coverage of `dcfs/*.cc` must not fall below the committed baseline,
`dcfs/coverage_baseline.txt` (98.90% of the lines and 93.81% of the branches on
2026-12-24; the file has the current numbers).

The baseline can only rise (russ, 2026-10-11: "You must not lower the coverage
baseline. That's why it exists. Only ever increase it."). Any fall below the
baseline, at two decimals, fails the job (`tools/coverage_gate.cc`); the 0.1
tolerance applies only to the note that a rise of 0.1 or more prints, naming the
new baseline. The note does not fail the job. The gate is self-checked
(`//tools:coverage_gate_test`) and fails on any branch count of 3 * 2^30
or more, which is a tooling artifact, not a count. The baseline began at 92.40%
lines and 73.30% branches (step 8.1). Once, by hand, two `bazel coverage` runs
of one commit were compared to measure the determinism the quiet kernel buys
(`docs/plan/notes/coverage-determinism-2026-10-08.md`); no CI job runs that
comparison.

**Diff coverage** (step 25.39a, `//tools/diff_coverage:check`,
CI job `coverage`): the total can stay above the baseline while a change adds
an uncovered branch, so the check reads the same combined lcov and the diff
of the pushed range, and fails naming each added or touched line and branch
with no hit that `docs/coverage.md` does not list with a reason ("Exempt
changed lines"). It is one `bazel run` that finds the report and makes the
diff itself and writes nothing into the checkout; the report costs a
`bazel coverage` run (40:50 with the test cache off and the build cache
warm, `docs/plan/notes/F277c-diff-coverage-cost-2026-10-30.md`), the check
seconds. The commands are in `tools/agents/README.md`
("diff_coverage_check"). The history gate also runs it, over the tests of the
`tools/` files a range changes, before main moves (`docs/coverage.md`, "Diff
coverage"), and analyses the whole tree under `tools/bazel coverage --nobuild`
("The analysis of the tree"). It is self-checked
by `//tools/diff_coverage:check_test`, and bedrock tests the program.

**What the number covers.** The report is taken from the small and medium
tiers only; the large and enormous tests and the
trace-validation guest runs are not in it. Headers, `bench/` and `tools/`
are reported but not gated. A line the suite reaches in a large test only
counts as uncovered. At the baseline of 2026-12-24 the covered tiers never take
about one branch in sixteen, which falls short of the rule that new code is
fully covered (`docs/coverage.md`).

**Gaps that cannot be covered** are listed with their reasons in
`docs/coverage.md`: a `flock` interrupted by a signal while blocked (no event
marks "blocked in it", and the project does not wait on timers), `flock` and
`fstatat` failures of the umount helper that no `--wrap` fake covers, a
`waitpid` failure that cannot happen, and a fork whose child never returns (the
parent leg of `RunUmount` may read 0 although it ran). Changed lines that need
no hit are listed there too ("Exempt changed lines").
The same file records the artifacts of the tooling
(branch counts of 2^32-1 from lost updates and from forks; both found by
measurement, fixed, and guarded by `@bedrock//test/qemu:cov_collect`).

## Mutation testing

`tools/mutation/` generates mutants of the protocol code and asks whether the
suite notices (`tools/mutation/README.md`; plan steps 26.5, 26.5b-d, 26.28 and,
for the model, 12.13). It is "a tool, not a test or a gate", so a surviving
mutant is a finding about a missing test.

**Scope.** C++: all of `dcfs/metadata_cache.cc` and `dcfs/backing.cc`; the
functions of `dcfs/dir_cache_fs*.cc` that call `Begin*`/`End*`/`Mark*` plus 13
named ones; four request handlers of `dcfs/fuse_dispatch.cc`
(`tools/mutation/scope.txt`). TLA+: `formal/dcfs.tla`, `ident`, `lifetime`,
`reval` and the four trace modules (`tla_scope.txt`; `dcfs.tla` alone yields
about 1,350 candidates).

**Operators.** C++ (`operators.py`, eight): `negate` (a condition becomes its
negation), `relational` (`<`/`<=`, `>`/`>=`, `==`/`!=`), `logical`
(`&&`/`||`), `enum-swap` (`kFound`/`kNegative`, `kPresent`/`kAbsent`),
`constant` (an integer literal becomes N+1, N-1 or 0), `delete-statement` (an
effect call becomes `(void)0`; a `Begin*`/`End*`/`Mark*` call becomes
`OkStatus()`), `status-return` (an error return becomes OK and the reverse),
`swap-args` (two adjacent same-typed arguments exchanged). TLA+
(`tla_operators.py`, nine): `negate`, `drop-guard`/`drop-conjunct`,
`drop-disjunct`, `swap-junction`, `relational`, `constant`, `durability` (flip
the sync argument of `Commit`), `drop-step`, `swap-step`. Places where a
mutant would be meaningless (logging, `DCHECK`, `ToString`, TLA+ `VIEW`
definitions) are listed in `arid.txt` and `tla_arid.txt`.

**What kills a mutant.** C++: `tools/bazel test --config=fast //dcfs/...` (the
small tier, including the invariant checker); survivors then face the
trace-validation tests (`//dcfs:dir_cache_fs_trace_test`). TLA+: the small
tier of `//formal/...`, then the medium tier (which includes the known-bug and
limitation tests). A killer is re-run without the test cache and a pass makes
the mutant `flaky`, not killed.

**Survivor policy.** A survivor is resolved by a new test, a deletion, or an
entry in `equivalent.txt` with a reason (43 entries today, among them `End()`
deletions on a path that returns at once after a refused interruption point,
each with a reason that the tool enforces; the list only grows with a
`Grows:` trailer). A survivor does not fail CI: only a tooling error (exit 2)
fails the job, as `mutation.yml` says.
Nothing will make it fail a push: that requirement (step 25.13,
`docs/plan/phases/25-style-convergence.md`) was never built, and russ dropped it
on 2026-12-28 ("drop the mutation testing requirement"). A survivor blocks a
merge only if a reviewer holds the step to it.

**When it runs.** In the rotation alone (russ, 2026-12-24, asked "Drop the
nightly C++ mutation testing?", that of the functions changed since the last
nightly: "Ok"): a survivor in new code shows within a week. The rotation
(`mutation.yml`,
every night; russ, 2026-12-24: "no random sampling. The tests must be
deterministic ... partition it into 7 groups that run on each night in the
week"): the group of the UTC weekday of the run's creation, every C++ (about
342) and TLA+ (about 1,121, small tier) mutant of it, with no sample, seed or
time budget. It publishes the `mutation-group-K` and
`mutation-group-K-survivors` artifacts, compares with the last run of the same
group, and writes the C++ score over the latest result of each of the seven
groups to the run's summary (the total counts suppressed and invalid mutants).
TLA+ survivors of the small tier are candidates, not gaps (14 of 20 drawn on
2026-12-24 were killed by medium and large tests).

**Recorded results** (the C++ sample and the TLA+ run in
`tools/mutation/README.md`, the 60-mutant sweep in
`docs/plan/phases/08-coverage-to-100.md:102`; the repository records no later
scheduled result):

| Run | Result |
|---|---|
| C++, step 8.2b | 60-mutant sweep (it fed 8.2c): 51 killed, 7 survived, 2 invalid; survivors killed by new tests (8.2c, 8.2e, 8.2f: 11 of 12 survivors) |
| C++, step 26.5d, 2026-10-08 | 354 mutants generated (343 to run, 11 suppressed); a sample of 30: 18 killed, 8 survived, 3 invalid, 1 flaky; survivors went to 8.2e |
| TLA+, step 12.13, 2026-10-09 | 20 mutants, small tier only: 11 killed, 9 survived, 0 invalid. Survivors include a `TypeOK` junction swap (checked only by medium and large configurations), two dropped `Next` disjuncts (`UnlinkSyscall`, `AttrChangeSyscall`), a flipped `S2` durability argument, and a dropped conjunct of `FileExactStrict`; no resolution is recorded |

The first full sweeps were samples. There is no recorded mutation score for
the current tree and no baseline file of survivors.

## Cost and I/O budgets

The aim is a mechanical bumper around performance regressions that does not
move with host load (russ, 2026-10-17). A test is held to what it costs, not
how long it took (`test/qemu/README.md`, "Budgets in three parts"). The budget
file, `syscall_budgets.txt`, is in `test/qemu/guest/` and is enforced by
`BudgetProblems` (`guest/daemon_calls.h`), with self-checks
(`run_qemu_cost_test`, `daemon_calls_test`, `cost_report_test`).

| Budget | File | What it holds | Tolerance |
|---|---|---|---|
| Backing syscalls, procfd syscalls, syncs, SQL statements and transactions per operation | `syscall_budgets.txt`; `syscall_traces_test`, plus ordered goldens | counts from `strace` and the checking daemon's cost counter | none; below passes |
| FUSE requests by opcode per user-level operation | `request_counts_test` | e.g. `ls -l` of 100 entries, exactly | none |
| Guest cost totals | none (reports on the COST and COST-DAEMON lines) | the disks' counts, the checked daemon's counters and the daemon's syscalls per file | none held: the request stream the kernel sends varies between identical runs; per-request costs are pinned exactly by `dcfs/transaction_counts.txt` |
| Slopes | `//dcfs:dir_cache_fs_slope_test` | SQLite statement steps, transactions, durable WAL fsyncs and backing syscalls of each operation class at N = 100 and 1000, bounded by `a*N + b` (`kSlopeBounds` in `dcfs/dir_cache_fs_test.cc`) | the bound |
| Instructions of each operation | `dcfs/instruction_counts.txt`; `//dcfs:instruction_counts_test_uml` | the instructions the request loop runs for 100 each of lookup, getattr, create, 4 KiB write, fsync, readdir of 100, rename, unlink, release and readlink, and for each again with the source's disk watched for `dcfs stats`, as a daemon does that finds one (`NAME_watched`), and for 100 looks at the disk's counters (`look`), counted by callgrind in a UML guest with time travel, of the `-c opt` build (dcfs, SQLite, Abseil and libc; not the test's own hooks, which are taken out by name, and any other test code in the loop fails the test); the same binary gives the same counts in every run, over layouts and host CPUs | `kInstructionPolicyPercent` (1%) above (explain the work) or below (lower the pin); a policy, not noise. The pins file is a ratchet (`# shrink-only: count prefix=op/ prefix=pass/`): a pin that rises needs a `Grows:` trailer. What a compiler could take away and ours does not yet (a coroutine's frame, resume and suspend code; not SQL, transactions or locks) may stand beside the pin in a `pass/` row, with its measured count, its place and the pass: russ, 2027-01-01: "'Future LLVM pass' becomes a valid exemption reason to the instruction ratchet. We note down each one, and work on them later." The row goes when its pass comes, and says that the pass is `general`, for any C++ program; one that is not stands there only with the date of russ's review |

Reading the table honestly:

- Counts of syscalls, requests and statement steps per operation are exact.
  A guest's totals (the disks' counts, the daemon's counters and syscalls) are
  reports on the COST and COST-DAEMON lines, held to nothing (russ, 2026-12-13
  and 2026-12-14: "Gate on the daemon's own counts."; "Your recommendation."):
  they depend on the kernel's asynchronous requests and on what it had cached.
  What a request costs is pinned by `dcfs/transaction_counts.txt`.
- CPU time is time, not a count, so it never decides
  (`docs/rules/style/load-agnostic-tests.md`,
  `docs/rules/style/deciding-measures.md`): `run-qemu.sh` prints it on every
  run (`dcfs CPU ... (reported, not held)`) and holds it to nothing (russ,
  2026-12-15, on `cpu_budgets.txt`: "Delete it").
- Budgets are pinned to the 6.18 kernel build; only a kernel bump may
  re-baseline them (and a number that grows needs a `Weakens:` trailer).
- Step 26.43 now owns `write_test_ext4`'s load-sensitive write count and the
  26.36 follow-ups.

**Step 26.41, mostly done** (its phase text says what is left), makes the
primary bumpers exact counts by backing-operation kind with zero tolerance,
replaces the two-point slope check with several geometrically spaced sizes that
must be exactly collinear, adds `EXPLAIN QUERY PLAN` checks that no SQL
statement does an unallowed full-table scan, and measures allocations at two
sizes with the slope held at zero (the bounded-memory check). Step 26.36
follow-up A would count user instructions instead of CPU time; it is not built.

## Stress, soak and benchmarks

- **Stress:** `fsstress` and `fsx` ([crash testing](#crash-and-fault-testing)).
- **Soak:** none. It was planned (phase 19) and dropped (russ, 2026-12-27).
- **Benchmarks:** `//bench:dcfs_bench` (google/benchmark) runs `Stat`,
  `OpenClose`, `SmallRead`, `Lookup`, `Readdir` on the backing, dcfs with
  default timeouts, and dcfs with zero timeouts, plus the same over a slow
  dm-delay backing; `Startup`, `Recovery`, `Memory`. `bench_smoke_test` runs in
  the small and medium tiers, `bench_full_test` in `full`. No timing is gated,
  so benchmarks guard that they run, not that they stay fast; the speed
  guard is the budgets above.
- **Real hardware:** the spare-disk trial (step 21.1, russ, 2026-10-11) ran on
  the production server: standby held under metadata work, a read woke the
  disk, and 175k files were listed over NFS with the disk asleep; russ's
  verdict was success. The final hardware check (21.2) was dropped (russ,
  2026-12-27).

## Supply chain

- **Pinned, hermetic dependencies.** Third-party code is fetched and built by
  Bazel (`MODULE.bazel`, `third_party/*/README.md` say how to update each pin);
  the C++ toolchain (LLVM 23.1.8 and a Debian sysroot) takes nothing from the
  host but glibc's runtime (the tests of `@bedrock//tools/toolchain`).
- **Reproducible builds.** `tools/bazel run //tools:reproducible_build` (CI job
  `reproducible`) builds the shipped `//dcfs:main` and the man page
  from two copies of the repository in two output bases with no disk cache and
  fails unless the outputs are byte-identical. Only one host has been measured.
- **Vulnerability scanning.** CI job `osv` (weekly, and on every push)
  scans each shipped dependency by upstream commit with osv-scanner; findings
  can be ignored only in `osv-scanner.toml`, each with a reason and an expiry
  date, and an expired ignore fails (`tools/sbom/`, `//tools/sbom:osv_inputs_test`).
  Test-only pins are scanned informationally.
- **Debian packages** (QEMU, busybox, mkfs tools) are pinned to one
  snapshot by their hashes (`@bedrock//third_party/debian/README.md`), and the
  kernels to a release by their tarball's sha256, so nothing in the test
  environment changes without a commit; the kernel-facts tests and the
  per-kernel budgets notice a deliberate bump.

## Process guarantees

These are rules, enforced partly by tooling and partly by review, from
`AGENTS.md`, `docs/style.md` and `docs/plan/process.md`.

- **Test first.** Every bug fix and behaviour change starts with a test that
  fails on the current code (`AGENTS.md`, "Test first";
  `docs/style.md` section 7). Where a bug cannot be reproduced
  deterministically (coroutine-only interleavings, a real power loss), the
  closest honest test is written and its limits stated (`docs/design.md`,
  "Test-first"). This is a rule checked by review; no tool verifies that a
  test failed first (russ, 2026-12-14, deleted the gate's proof).
- **Never weaken a test** to make it faster or to make it pass (`AGENTS.md`,
  "Test weakening"). Gates that could rot into vacuous passes
  carry self-checks (above).
- **One review of a code change.** One reader reads the diff once and
  reports defects in behaviour or in tests, and checks that each behaviour
  change has a test that fails without it; a fix is read by itself
  (`AGENTS.md`, "One review"). Docs, the plan and follow-up
  rows are not reviewed. The ledgers of older reviews are under
  `docs/plan/review-findings/` and `docs/plan/audits/`.
- **A history gate before main moves.** It judges the range once: the range
  checks, then every test of the tree at the tip through Bazel, a cached pass
  counting; the weakening check stays (`docs/rules/process/landing.md`). It does not prove
  test-first: that is the review's question (russ, 2026-12-14).
- **The model is kept in step with the code.** A protocol change updates the
  TLA+ model in the same change
  ([protocol change updates the model](/docs/rules/style/protocol-change-updates-model.md)).
  For the directory model, trace validation fails if the code does, in a trace a
  test produces, something the model does not allow; other models' validators
  run on harness traces only (see the formal-model section).
- **CI.** CI runs on pushes to main, on pull requests and weekly; the
  history gate that runs before main moves is what gates a change, and a
  red run on a merged commit is fixed first (`AGENTS.md`).

## Known gaps and open risks

This section is the reason to be cautious. Each item names what is untested
or unmodelled and the planned step that would address it, if there is one.

**Model scope.**

- The protocol is modelled for one directory under small bounds; children,
  hard links, cross-directory renames, writable opens, out-of-band changes
  and failed cache writes are not (see
  [What the model does NOT cover](#what-the-model-does-not-cover)). Unit tests
  and the runtime checks cover some of these, not by exhaustive search.
  Closes: no step plans a multi-object protocol model; 12.21 (an abstraction
  map) would at least register what is abstracted.
- There is no refinement proof against an ideal filesystem (12.16, row F4111).
- The kernel's FUSE caching is modelled apart from the directory model
  (`kcache.tla`, step 12.20a), not in it. The identity and durability claims
  that depend on kernel behaviour rest on `handles_test`, `nfs_test`,
  `sqlite_durability_test`, the power-cut tests, the guests and the kernel
  facts tests (`kernel_facts_*_test.cc`), which pin the kernel facts listed
  above and nothing about handles, generations or `syncfs`.
- The backing filesystem's crash behaviour is one of three modelled regimes.
  Whether real ext4, xfs and btrfs stay inside them is tested by ACE sequences
  and litmus programs, not proved.
- Vacuity, reachability of every disjunct and the argument for omitting
  `CacheDurable` are not mechanically checked (12.27, row F4114). Known-bug
  variants and the TLA+ mutation tool partly stand in; the first TLA+ mutation
  run had nine survivors of twenty, unresolved in the record (that run was small
  tier only, by design, and the README expects the medium tier to kill some, for
  example `Next`'s disjuncts, which `MC_small` reaches).
- Trace validation covers the traces the tests produce; whole classes of
  step end a trace instead of being validated (listed above). The file part
  of `dcfs.tla` has none (12.11b); the `reval`, `lifetime` and `ident`
  validators see harness traces only, never guest traces.
- State counts in the README are hand-edited and in places inconsistent
  (12.27 item 9).

**Concurrency and platform.**

- The daemon is single-threaded and requests are never concurrent in the real
  code; the concurrent behaviours (coroutines, io_uring) exist only in the
  model and the forged-request harness. No race detector runs.
- Every test runs on 6.18, the default kernel, in development and in the
  local gate. QEMU guest tests also have a variant on the newest stable release
  (`test/qemu/kernel_variants.bzl`), of which the local gate runs the push set
  alone: CI runs that set on every push to main and every variant nightly
  ([Other kernels](#other-kernels)). Kernels between two
  tested ones are assumed to work (`docs/design.md`, "Kernels between two
  tested kernels are assumed to work"). Trace tests have no variants.
- Power loss is simulated (dm-flakey drops, QEMU kill), not real; the
  hardware trial (21.1) was a manual run on one server. There is no soak
  test and no final hardware check: both were dropped (russ, 2026-12-27).
  No result here comes from production use.
- Loopback tests include the NFSv4 re-export (`nfs_test_uml`) and the
  NFSv3 and NFSv4.2 source checks (`nfs_source_test_<fs>_uml`). On ext4
  and btrfs the latter reject a cache from another export with the same
  fsid. Both UML boots must issue the same disk requests. These tests
  have no QEMU run on the other kernel series.

**Coverage and mutation.**

- Branch coverage was 93.81% and line coverage 98.90% over the small and medium
  tiers on 2026-12-24 (`dcfs/coverage_baseline.txt`), against a rule that new
  code is fully covered. Large-tier-only paths
  count as uncovered; documented unreachable gaps are few and listed. Closing
  this is phase 8 ("coverage to 100"), still in progress, and milestone M4
  names a coverage target.
- Mutation testing is a sample, not a sweep: the recorded C++ sweeps ran 30
  and 60 mutants; there is no recorded current score or survivor baseline;
  survivors do not fail CI, and will not (russ, 2026-12-28; step 25.13).

**Flaky and load-sensitive tests, as documented.**

- The wall-clock hang guards are deliberately generous.
- I/O write counts of long-running tests move with writeback timing (above).
  CPU time is reported, never held. Step 26.34 triaged the
  load-sensitive tests of 2026-10-17; follow-ups remain open in
  `docs/plan/phases/26-bumpers.md`.
- The weekly `noisy` run is a search for races whose findings do not gate
  anything (`ci_noisy` exits 0 on test failures; it fails only when the
  runs of one test print different verdicts). The repository records no
  result of it.
- Tests whose verdicts still depend on time are listed under "Verdicts should
  be made of events" above; step 26.43 ("Load-agnostic to zero", M2)
  owns the rest.
- ASan and non-KVM runs differ from the default: some tests are
  incompatible with sanitizers, and without KVM, in CI, the xfstests and the
  xfs and btrfs pjdfstest runs are skipped.

**Differential testing.**

- xfstests: about 549 tests per filesystem are "not run" by their own reasons
  (no block device, no features FUSE has); the 40 slow tests and the native
  comparison are not run in CI.
- The full SibylFS run is manual.
- Credentials: step 17.2d (supplementary groups read from `/proc/<pid>/status`
  are wrong for credential-overriding callers such as `nfsd`, relevant to the
  NFS-export target; uid 0 without `CAP_FSETID` keeps setgid); step 17.2f
  (`credentials_test` is a hand-picked set; completeness is not shown); step
  17.2g (passthrough writes carry the daemon's `CAP_SYS_RESOURCE`, so ext4's
  root-reserved blocks are open to every caller: `fs/fuse/backing.c:122`,
  `fs/ext4/balloc.c:654-657` (Linux v7.3-rc7)). All three were handled since;
  `docs/limitations.md` has what is left.
- Behaviour that differs from the backing today: kernel-blocked syscalls are
  uninterruptible; atime of directories and symlinks is the cache's; mtime and
  ctime after a store through a shared mapping following the last close are
  late; a frozen backing holds the whole daemon, cached reads included; no
  submounts or btrfs subvolumes (boundary stubs instead); the kernel's caches
  are not invalidated on out-of-band changes; and the setuid/setgid gaps
  (`docs/limitations.md`). These are documented and pinned by expected-failure
  lists or limitation configurations, but they are departures from the stated
  specification.

**Process.**

- Test-first and the review are enforced by a reader, not a tool.
- The planned dependency-injection step (25.41) and the shell-to-C++
  port of guest tests (plan M2) are open; until they land, many guest tests
  are shell scripts of the older style.
- `tools/bazel test //tools:repo_shape_test` sees only what Bazel's sandbox
  sees; untracked files in the workspace are not part of the sandbox's inputs.
  `tools/bazel run //tools/repo_shape` sees them: it reads the checkout.

## How to check these claims yourself

Run each from a checkout with `/dev/kvm` writable (without it guests fall back
to emulation, 2-9x slower and some jobs skip). Plain `bazel` from the
checkout.

```bash
# Test counts by tier (the numbers move with every change)
for s in small medium large enormous; do
  tools/bazel query "attr(size, $s, tests(//...))" | wc -l; done
tools/bazel query 'attr(tags, manual, tests(//...))' | wc -l
tools/bazel query 'kind(_tlc_test, //...)' | wc -l
tools/bazel query 'kind("_tla_trace.*", //...)' | wc -l

# The developer tiers
tools/bazel test --config=fast //...          # about a minute with KVM, once built
tools/bazel test --test_size_filters=small,medium //...

# The formal model (about 20 minutes; no KVM needed for TLC itself)
tools/bazel test //formal/...
tools/bazel test //formal:small_test
tools/bazel test //formal:known_bug_crash_f1_phase1_not_durable_test
# Trace validation (runs under TCG without KVM, slower)
tools/bazel test //dcfs:dir_cache_fs_trace_test //test/qemu:trace_crash_test

# Conformance and differential tests
tools/bazel test //test/qemu:pjdfstest_test_ext4 //test/qemu:sibylfs_test_ext4
tools/bazel test //test/qemu:kernel_facts_test_ext4 \
           //test/qemu:kernel_facts_test_xfs //test/qemu:kernel_facts_test_btrfs
# the kernel facts tests on the default kernel; their variants on the others
# are manual, and CI runs them (ci_test_driver --tag=dcfs-kernel-push
# --include-manual)
tools/bazel test $(tools/bazel query 'filter("kernel_facts_", tests(//test/qemu:all))')
# slow; CI runs it per backing fs
tools/bazel run //tools:ci_test_driver -- --tag=xfstests-ext4

# Crash and fault tests
tools/bazel test //test/qemu:fault_ace_test_ext4 //test/qemu:fault_power_kill_test_ext4 \
           //test/qemu:sqlite_durability_test_ext4 \
           //dcfs:dir_cache_fs_fault_sites_test

# Sanitizers
tools/bazel test --config=asan //dcfs:all
tools/bazel test --config=ubsan //dcfs:all

# Coverage and its gate (the same steps as CI's coverage job)
tools/bazel coverage --test_size_filters=small,medium //...
cat dcfs/coverage_baseline.txt                                   # lines, branches
tools/bazel run //tools:ci_test_driver -- --coverage --test_size_filters=small,medium

# Mutation testing (see tools/mutation/README.md for the full workflow)
tools/bazel run //tools/mutation:mutate -- --help
cat tools/mutation/scope.txt tools/mutation/equivalent.txt

# Reproducible build and the gates' self-checks
tools/bazel run //tools:reproducible_build
tools/bazel test //tools/... //test/qemu:run_qemu_verdict_test \
           //test/qemu:run_qemu_cost_test

# What CI runs, and its schedule
less .github/workflows/ci.yml .github/workflows/mutation.yml
less test/qemu/README.md     # tiers, budgets, gates and their self-checks
less formal/README.md        # the model, its tables and its limits
less docs/plan/review-findings/*/*.tsv
```

To check that a regime bites, break something and watch it fail: remove a
`MarkUnknown` call in `dcfs/metadata_cache.cc` and run
`tools/bazel test --config=fast //dcfs/...` (the mutation tool automates this);
put `BugEffectBeforeSyscall`-style behaviour back by running a known-bug target
and read its expected counterexample in `bazel-testlogs/formal/<test>/test.log`.

