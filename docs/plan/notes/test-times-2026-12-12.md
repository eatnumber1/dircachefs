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

Cannot use it: the nine tests whose rows in `test/qemu/test_needs.txt`
name `real_time` (`fault_freeze_test` and `fault_recover_test` cells,
`fault_selftest_test`, `cancel_test`). They give something a real
duration to finish in. That is a verdict on a time bound, which the
no-timers rule already wants gone; once it is, they can move too.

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
