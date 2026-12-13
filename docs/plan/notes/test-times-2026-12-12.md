# How long the tests run

Written by: Claude Fable 5.2 (Dircachefs Main), 2026-12-12. russ: "Keep
track of how long tests run for. if they run for a long time, we need to
figure out how to speed them up or move them into postsubmit".

## The measurement

The time of every test in lane 68's `bazel-testlogs` after a whole-tree
`bazel test --config=remote --keep_going //...` at 5aa6e566e: the `time`
of each `test.xml`, the largest shard or run of a target. One sample each,
as the cache served it: a result may come from an emulating executor or
from this machine with KVM, and the two differ (`destroy_test` is 445 s
here and took 2562 s emulated on 12-11). Measure again after each
whole-tree run and replace the table; a row follows a test that stays
long.

| | |
|---|---|
| Tests with a time | 1517 |
| Sum of their times | 44,344 s (12.3 hours, one after another) |
| Over 15 minutes | 2 |
| Over 5 minutes | 33 |
| Over 1 minute | 167 |

A change under `dcfs/` reruns nearly every guest test. The executors run
them side by side, so such a landing cannot take less than its longest
test: 27 minutes today.

## The tests over 5 minutes

| Seconds | Test |
|---|---|
| 1612 | `//test/qemu:xfstests_3_test_xfs` |
| 991 | `//test/qemu:idle_long_test` |
| 858 | `//test/qemu:pjdfstest_rename_test_btrfs` |
| 825 | `//test/qemu:sibylfs_sample_test` |
| 705 | `//test/qemu:pynfs_test` |
| 698 | `//test/qemu:pjdfstest_rename_test_xfs` |
| 678 | `//test/qemu:xfstests_17_test_xfs` |
| 674 | `//test/qemu:setid_diff_test_xfs_copy_file_range` |
| 662 | `//test/qemu:xfstests_17_test_ext4` |
| 641 | `//test/qemu:xfstests_3_test_ext4` |
| 569 | `//test/qemu:pjdfstest_rest_test_xfs` |
| 494 | `//test/qemu:bench_full_test` |
| 490 | `//test/qemu:setid_diff_test_xfs_zero` |
| 453 | `//formal:small_coverage_test` |
| 445 | `//test/qemu:destroy_test` |
| 428 | `//test/qemu:sqlite_durability_test_xfs` |
| 425 | `//test/qemu:setid_diff_test_xfs_fallocate` |
| 418 | `//test/qemu:setid_diff_test_ext4_otrunc` |
| 417 | `//test/qemu:xfstests_13_test_xfs` |
| 415 | `//test/qemu:sqlite_durability_test_btrfs` |
| 407 | `//test/qemu:setid_diff_test_btrfs_truncate` |
| 404 | `//test/qemu:xfstests_21_test_xfs` |
| 404 | `//test/qemu:setid_diff_test_btrfs_write` |
| 374 | `//test/qemu:setid_diff_test_xfs_truncate` |
| 370 | `//test/qemu:pjdfstest_rename_test_ext4` |
| 361 | `//test/qemu:cancel_inventory_test` |
| 347 | `//test/qemu:xfstests_2_test_ext4` |
| 331 | `//test/qemu:setid_diff_test_ext4_zero` |
| 329 | `//formal:rename2_nolock_test` |
| 324 | `//formal:large_test` |
| 318 | `//test/qemu:xfstests_17_test_btrfs` |
| 314 | `//test/qemu:pjdfstest_rest_test_btrfs` |
| 312 | `//test/qemu:pjdfstest_rest_test_ext4` |

By kind: 11 xfstests shards, 6 pjdfstest targets, 9 `setid_diff_test`
cells, 2 `sqlite_durability_test`, 3 TLA+ checks under `//formal`, and
`idle_long_test`, `sibylfs_sample_test`, `pynfs_test`, `bench_full_test`,
`destroy_test`, `cancel_inventory_test`.

## What to do with a long test

In this order, per test (row F1501):

1. Find where its time goes (boot, image build, the cases themselves, an
   emulated CPU) and cut that.
2. Split it, so that no part is long: more shards, or one target per
   group of cases.
3. Move it to postsubmit: out of the run a landing waits for, run on
   main after each landing and reported, a red one fixed first. This
   takes a test out of the gate, so each move is russ's decision.

The bound proposed to russ: no test a landing waits for runs over 5
minutes.

## Audit: tests that UML's time travel would speed up

russ, 2026-12-12: "idle_long_test can use UML's time travel. In fact, do
an audit for tests that speed up with UML time travel". Time travel
(`time-travel` on a UML kernel built with `UML_TIME_TRAVEL_SUPPORT`) jumps
the guest's clock over the time it would sleep, so it removes waiting and
nothing else.

How much waiting there is. The logs of 367 guest tests in lane 68 carry
`run-qemu.sh`'s time line, all emulated: 38,447 s of guest wall time and
36,692 s of host CPU. So about 95% of the time of the guest tests is the
emulator computing, which time travel does not touch; running on UML at
all, with no emulator, is what touches that. Wall minus CPU understates
the waiting, since an emulated guest that sleeps still costs host CPU
(`idle_long_test` sleeps 600 s by design and shows 261 s), so the table
gives the larger of the two where the wait is known from the script.

| Test | Wall, s | Waiting, s | What it waits for |
|---|---|---|---|
| `idle_long_test` | 991 | 600 | `IDLE_SECS=600`, an idle mounted daemon |
| `pynfs_test` | 704 | 325 | NFS lease and grace periods |
| `cthon04_tlock1_ext4_nfs4` | 350 | 238 | NFS lock waits |
| `cthon04_tlock1_ext4_nfs3` | 357 | 232 | NFS lock waits |
| `pjdfstest_chown_test` (3 cells) | 220 to 243 | 76 to 90 each | one-second sleeps for timestamps |
| `cthon04_failure_test` | 170 | 66 | NFS waits |
| `idle_short_test` (3 cells) | 102 to 106 | 60 each | `IDLE_SECS=60` |
| `pjdfstest_rest_test` (3 cells) | 313 to 569 | 30 to 45 each | one-second sleeps |
| `mount_dcfs_test` | 87 | 40 | dm-delay |
| `nfs_test`, `nfs_backing_test` | 57, 41 | 12, 14 | NFS waits |

About 2,100 s of waiting in all, 5% of the 44,344 s of every test, but it
holds two of the five longest tests.

Untested: the nine tests whose rows in `test/qemu/test_needs.txt` name
`real_time` (`fault_freeze_test` and `fault_recover_test` cells,
`fault_selftest_test`, `cancel_test`). The label was written by hand and
nobody has run them under time travel. A sleep until an uptime, or a fixed
interval, is what time travel is for: it becomes a jump (russ). What may
differ is a wait that races a clock against disk I/O: upstream's
`arch/um/kernel/time.c` moves an idle guest's clock to the next timer
event and `ubd_kern.c` has no time-travel handling, so Main reads it as
the clock moving while a host read is outstanding; russ expects a process
in I/O wait to hold the clock. The first test on the time-travel kernel
decides it (row F1503): a direct read from a ubd disk raced against a
one-second timer. If the read holds the clock the label goes; if not,
those tests wait on their events instead, which the no-timers rule wants
anyway.

What is missing before any of them moves:

1. A UML kernel with `UML_TIME_TRAVEL_SUPPORT`: no target builds one
   (`third_party/linux/README.md`). The mode is plain `time-travel`, not
   `inf-cpu`, because these tests and their COST lines measure CPU time.
2. The time-travel environment leaves `real_time` out of what it
   provides; the need exists for this.
3. `idle_long_test` and `idle_short_test` need `io_counters`, which
   `test/qemu/uml_provides.txt` does not list.
4. The shell-test runner on UML refuses `needs`, power cuts, more than
   one boot, RAM disks and systemd images (`test/qemu/refusals.bzl`).

First step (row F1503): the time-travel kernel and `idle_long_test` on
it, which shows the saving on the test russ named; then the NFS tests.

## Where the time goes (measured 2026-12-12, evening)

- **Every guest test is emulated.** All 333 guest logs in lane 68 say
  "using tcg": the executors have no `/dev/kvm`, and the remote build
  service offers none (russ). Bazel's time for them is 32,109 s, of which
  31,915 s is inside the guest and 30,496 s is the emulator's CPU. dcfs's
  own CPU, as the guest counts it, is 7,325 s (23%). Tests do not move to
  the local machine (russ).
- **The emulator's settings are not a lever.** Two runs each, remote,
  uncached: `xfstests_1_test_ext4` 126.0 and 124.9 s as today, 132.6 and
  127.1 with `mitigations=off`, 128.2 and 105.4 with `-cpu qemu64`;
  `pjdfstest_chown_test_ext4` 324.0 and 243.5, 318.4 and 249.6, 309.0 and
  230.6. Two runs of one setting differ by more than the settings do: the
  executors differ in speed by about a third.
- **Work that does not depend on dcfs ran on every dcfs change.** The nine
  pjdfstest targets spent 37% of their time (1,433 of 3,904 s) running
  the suite on the backing with no dcfs. Since 2026-12-12 that run is
  `pjdfstest_<shard>_native_test_<fstype>` on `:initramfs_no_dcfs`
  (`qemu_test`'s `no_dcfs`), cached across dcfs changes. Same shape, not
  yet split: `sibylfs_sample_test` (526 scripts, each through dcfs and on
  the backing, 719 s), `setid_diff_test` (24 cells, 736 cases each, 62 to
  369 s a cell), the SQLite durability tests, `caller_capabilities_test`.
- **xfstests spends as long on tests that do not run as on tests that
  pass.** Over the shard logs: 469 passing runs take 7,363 s; 1,712 runs
  end "notrun" after 4.0 s each, 6,870 s, about 15% of all test time.
  They are the about 574 tests a file system that
  `guest/xfstests.<fstype>.notrun` already lists with their reasons
  (reflink, a block-disk scratch device, missing tools, encryption), run
  only to see that they still do not run. Proposed to russ: the shards
  skip them and a postsubmit target per file system runs exactly those.
- **One test of one shard:** `generic/014` on xfs takes 318 s, 150 s of it
  dcfs's own CPU (row F1475 is the like case for unlink).

## What was cut on 2026-12-13

Measured on the executors (emulated), each number from runs of that night;
one or two samples each, and the executors differ by about a third.

- **The guest's memory sampler was half an idle guest's CPU.** guest/init
  ran an awk loop that read every process's status file ten times a
  second. `idle_short_test_ext4`: 64 to 67 s of host CPU with it, 31 to 33 s
  when it sampled once a second. Starting processes was not the cost: a
  C++ sampler that started none used 68 to 74 s. What costs is reading
  the status files, most of them kernel threads'. `/bin/mem_sampler`
  rereads a kernel thread every tenth sample and keeps three words of a
  status file: 28 to 33 s, with about 800 samples where the awk took 480.
- **`sibylfs_sample_test`, 730 s, is four guests of 115 to 149 s.** The
  same 526 scripts. Its backing half (161 to 178 s) is a native target.
  Of what is left, dcfs's own CPU is about half: 0.65 s a script (F1475).
- **One xfstests case was most of its shard.** `generic/585` alone is
  626 s on ext4 and 667 s on xfs, 289 s of it dcfs's CPU; in a shard its
  last 290 s were counted to the test after it (`generic/634` is 15 s
  alone, 272 s after 585). With `generic/014`, `446` and `585` in guests
  of their own, shard 3 is 84 s on ext4 (686 s) and 128 s on xfs
  (1612 s), shard 17 on xfs 259 s (598 s).
- **`destroy_test`, the longest local test, is the same cost.** 445 s
  with KVM for 20,000 files written through dcfs: about 22 ms a file.
- **A gate's cheap checks waited for a landing lock.** Three sessions,
  two locks: a one-second refusal came after 505 s, and a gate's first
  tool build waited 11 minutes. The gate now takes the lock from BEFORE
  onward, and a remote `bazel run --script_path` of a tool reserves
  nothing.

- **`pynfs_test`, 717 s, is four guests of 179 to 252 s.** Of the 717 s
  only 189 s was CPU: the rest was waiting, each server-reboot code
  (REBT) for a grace period on both exports. The two pairs of REBT codes
  have a guest each.
- **`pjdfstest`'s rename shard, 335 to 345 s on xfs and btrfs, is two.**
  `rename/` alone was 278 s of it (`chmod/` 47 s), two of its files 70 s
  each; by file number the halves take 97 to 211 s.
- **`destroy_test` is slow for the test-only invariant checker, not for
  dcfs** (Product, measured here with KVM): the checking build costs
  6.3 ms of daemon CPU a file at 5,000 files and 13.4 ms at 20,000, the
  shipped build 2.3 and 2.4 ms. `InvariantChecker::NoneDirtyUnlessAny`
  scans every dirty row at the end of each request. Every medium guest
  boots that build, so its fix (Product, lane 104) is a saving for all
  of them. The earlier bullet's "22 ms a file" is mostly this.
- **`sibylfs_sample_test` is many cheap requests** (Product): 80,122
  FUSE requests for its 526 scripts, 0.82 ms of daemon CPU each with
  KVM.

Tests over 300 s in the whole-tree gate run at a3c312e28: `idle_long_test`
742 s, `xfstests_generic_585_test_ext4` 491 s, `destroy_test` 360 s (local),
`pjdfstest_rename_test_btrfs` 345 s, `pjdfstest_rename_test_xfs` 335 s,
`sqlite_durability_test_btrfs` 308 s: six, where the table above has 33.
The remote part of that gate was 858 s for 444 tests run, the local part
678 s.

After the checker's fix and the pjdfstest split (gate at 355e8d541): three
tests over 300 s, `idle_long_test` 744 s, `xfstests_generic_585_test_ext4`
466 s and `setid_diff_test_xfs_copy_file_range` 313 s; the remote part 814 s,
the local part 564 s (it was 815 s the gate before: `destroy_test`).

- **`setid_diff_test` is the checking daemon's CPU.** Its slowest cell is
  241 s of daemon CPU for 1,107 cases. Product, with KVM: about 40 FUSE
  requests a case at 0.65 to 0.69 ms each, 38% of the daemon's samples in
  the invariant checker, of which the part that grows is a recount of held
  descriptors at each request's end. Product is making that recount
  proportional to what a request changed. A native split would not help:
  the backing half is the small part.
- **The stress tests pass on the executors** with their `smp` need lifted
  (row F1510 has the times): host CPU is 1.15 to 1.32 times the guest's
  wall, so an emulated guest's two CPUs do run in parallel part of the
  time.

What bounds the remote part now is in row F1509.

## How much one emulated test's time varies (2026-12-13)

Sixteen fresh runs of `cancel_inventory_test` on the executors, one batch
(`--runs_per_test=16 --nocache_test_results`): fourteen took 97 to 136 s
and two took 282 s, 2.9 times the fastest and 2.3 times the median. In the
two slow runs host CPU equals the wall (281.5 of 281.7 s) and the harness
reports 1 to 2% CPU pressure: they were not waiting for a CPU, the
emulation itself ran at less than half speed. An earlier run of the same
test, every step 2.0 to 2.6 times slower with 2% pressure, was the same
thing. So about one run in eight of an emulated guest takes more than
twice the usual time for a reason the pressure figure does not show; the
executors are a mix of CPU models (EPYC 9575F, 9754 and 9755 were seen),
and which one a run got is not in its log. Consequences: a test's time on
the gate's `slow:` list is one draw from this spread, not the test's
time; and nothing may be judged by an emulated guest's wall time. To do:
print the host's CPU model in the harness's log, so a slow run names its
machine.
