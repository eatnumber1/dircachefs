# F1335: shard 6 (xfstests ext4) fails on generic/130

## Finding

Shard 6 fails at main's tip because generic/130 ("Append test") fails.
It fails the same way on native ext4 in the guest, with dcfs not
involved, so on current evidence dcfs does not cause it.

## What changed outside the tree

Two packages moved: linux-virt 6.18.65-r0 to 6.18.66-r0 and busybox
1.37.0-r31 to 1.37.0-r32 (resolved.json of each alpine_package repo
in the output bases fetched 2026-11-28 and 2026-12-01; xfstests-tools
2.3.2-r1, fstools, dmsetup, gawk, strace and qemu are unchanged). Alpine
packages follow the branch v3.24, so the fetch of 2026-12-01 21:34 got
the newer packages; the F1131 passing run was taken at 11:18 that day.

## Counts

- generic/130 alone through dcfs at main's tip: 3 of 3 fail, same diff
  (the Append test).
- generic/130 alone on native ext4 (no dcfs), 6.18.66: 3 of 3 fail with
  the same Append diff.
- generic/130 alone on native xfs and btrfs, 6.18.66: 2 of 2 fail each
  with the Append case (`.review/g130-native-xfs-btrfs.log`).
- Shard 6 at main's tip: fails.

Runs: `.review/f1335-g130-alone-run{1,2,3}.log`,
`.review/f1335-g130-native-run{1,2}.log`, `.review/g130-native-tip.log`,
`.review/f1335-shard6-run{1,2}.log` in lane-74 (scratch, not committed).

## Not run

- The clean 6.18.65 against 6.18.66 A/B (a copy of the old Alpine
  linux-virt repository as an override_repository): the worker's copy
  command was denied, and the A/B was not retried.
- A shard 6 run at a8e506f34 beside the F1131 capture: the capture does
  not record the kernel version, so the digests cannot be compared.

## Reproducer

Boot the xfstests guest and run generic/130 on native ext4. It fails
without dcfs.

## Decision (Brooks, Main)

Pinning is out (third_party/alpine/README.md). generic/130 is listed in
`test/qemu/guest/xfstests.excluded` for every file system. The package
commit between 6.18.65 and 6.18.66 is not yet named: the stable
changelog fetch was refused by admission, and ~/Sources/linux has no
6.18.y tags.
