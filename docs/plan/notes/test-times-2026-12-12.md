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
