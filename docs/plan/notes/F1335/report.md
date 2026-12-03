# F1335: shard 6 (xfstests ext4) fails on generic/130

## Finding

Shard 6 fails at 73662f929 (main) because generic/130 ("Append test")
fails. The same Append diff appears with dcfs not involved (native runs
below), so on current evidence dcfs does not cause it.

## What changed outside the tree

Two Alpine packages moved between the F1131 passing run and this one:
linux-virt 6.18.65-r0 to 6.18.66-r0 and busybox 1.37.0-r31 to
1.37.0-r32 (resolved.json of each alpine_package repository in the
output bases fetched 2026-11-28 and 2026-12-01; these files are outside
the tree). Unchanged: xfstests-tools 2.3.2-r1, fstools 6.17.1-r1,
dmsetup 2.03.35-r3, gawk 5.3.2-r2, strace 1.0.8-r6, qemu and qemu-img
1.2.1-r0. Alpine packages follow the branch v3.24, so the fetch of
2026-12-01 21:34 got the newer packages; the F1131 passing run is
docs/plan/notes/F1131/captures/xfstests-all18-green.log, dated
2026-12-01T11:18. That capture shows shards 6 PASSED on ext4, xfs and
btrfs, with no per-test lines, so it does not show generic/130 itself
passing.

## Captured in the tree

- Shard 6 ext4 through dcfs at 73662f929, generic/130 failing:
  docs/plan/notes/F1335/captures/shard6-red-at-parent.log
- The same shard with generic/130 excluded, passing:
  docs/plan/notes/F1335/captures/shard6-green-tip.log

## Not captured in the tree

These runs were made in lane-74 and are scratch, not evidence here:

- generic/130 alone through dcfs: 3 of 3 fail, same Append diff.
- generic/130 alone on native ext4 (no dcfs), 6.18.66: 3 of 3 fail with
  the same diff.
- generic/130 alone on native xfs and btrfs, 6.18.66: 2 of 2 fail each.
  These ran `xfstests_dev_native_test_{xfs,btrfs}` with its cmdline
  edited to run generic/130 alone natively (xfstests_run=generic/130,
  xfstests_timeout=120, xfstests_native=1); the edit was not committed.

## Not run

- The clean 6.18.65 against 6.18.66 A/B (a copy of the old Alpine
  linux-virt repository as an override_repository): the worker's copy
  command was denied, and the A/B was not retried.
- A shard 6 run at a8e506f34 beside the F1131 capture: the capture does
  not record the kernel version, so the digests cannot be compared.
- Which package causes the failure: answered by
  docs/plan/notes/F1335/investigation.md, which supersedes this note's
  cause: the native failure is musl's `RWF_NOAPPEND` in `pwrite()` and
  holds on 6.18.65 too; busybox plays no part.

## Reproducer

Boot the xfstests guest and run generic/130 on native ext4. It fails
without dcfs.

## Decision (Brooks, Main, 2026-12-02)

Pinning is out (third_party/alpine/README.md). generic/130 is listed in
`test/qemu/guest/xfstests.excluded` for every file system, temporarily:
russ, 2026-12-02: "Please have an agent investigate the generic/130
failure. If necessary we can exempt it only until we move away from
Alpine". F1338 lists it as a test to re-enable at the switch. The cause is in
docs/plan/notes/F1335/investigation.md (Alpine's musl, not a package
that moved).

Whether dcfs without passthrough opens the backing file with the
caller's `O_APPEND` and so appends where a native `RWF_NOAPPEND` write
does not is row F1348 (owner Ritchie).
