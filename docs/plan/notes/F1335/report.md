# F1335: shard 6 (xfstests ext4) fails on generic/130

The cause is in docs/plan/notes/F1335/investigation.md; this note holds
what was seen first, which runs are captured in the tree and the
decision.

## Finding

Shard 6 failed on ext4 because generic/130 ("Append test") failed. The
same Append diff appears with dcfs not involved: the committed native
ext4 captures, docs/plan/notes/F1335/captures/g130-native-ext4-6.18.65.log
and g130-native-ext4-6.18.66.log, so dcfs does not cause it.

## What changed outside the tree

The Alpine packages follow the branch v3.24, so a later fetch got newer
ones than the fetch of 2026-11-28 that the F1131 passing run used.
Compared, package by package, are the resolved.json files of every
alpine_package repository in two Bazel output bases under
`~/.cache/bazel/_bazel_russ/` (outside the tree and not captured):
`78421544cb2185fc8a80191305c3f3a3` (written 2026-11-28, lane-59's) and
`6d0a27399d80a230edb65e8c99be9233` (written 2026-12-01 21:35, lane-74's).
These changed and no other:

- linux-virt 6.18.65-r0 to 6.18.66-r0
- busybox-static 1.37.0-r31 to 1.37.0-r32
- qemu, qemu-system-x86_64, qemu-edk2-i386-vars and qemu-img 11.0.3-r0
  to 11.0.5-r0; xen-libs 4.21.2-r5 to 4.21.3-r0 (qemu's)
- libcrypto3 (xfstests-tools and lane-git) and libssl3 (lane-git)
  3.5.9-r1 to 3.5.10-r0

musl stayed 1.2.6-r3, xfsprogs 7.0.1-r0 and coreutils 9.11-r0. The
F1131 passing run is docs/plan/notes/F1131/captures/xfstests-all18-green.log,
dated 2026-12-01T11:18. That capture shows shard 6 PASSED on ext4, xfs
and btrfs, with no per-test lines, so it does not show generic/130
itself passing.

## Captured in the tree

- Shard 6 ext4 through dcfs, generic/130 failing, on 453797b7a (main's
  73662f929 plus this note only):
  docs/plan/notes/F1335/captures/shard6-red-at-parent.log
- The same shard with generic/130 excluded, passing:
  docs/plan/notes/F1335/captures/shard6-green-tip.log
- Native ext4 and through dcfs, on each kernel: the four g130-*
  captures named in the investigation.

## Not captured in the tree

These runs were made in lane-74 and are scratch, not evidence here:

- generic/130 alone through dcfs: 3 of 3 fail on 6.18.66.
- generic/130 alone on native xfs and btrfs, 6.18.66: 2 of 2 fail each.
  These ran `xfstests_dev_native_test_{xfs,btrfs}` with its cmdline
  edited to run generic/130 alone natively; the edit was not committed
  (the exact cmdline is under Reproducer).

## Not run

- A shard 6 run at edce62cbb, the lane commit the F1131 xfstests capture
  (`docs/plan/notes/F1131/captures/xfstests-all18-green.log`) was taken at
  (on main as 91c81f0db, same subject; the capture's note says its code
  equals a8e506f34's, which I did not check), to compare the guest image
  and kernel digests of the two runs: that capture does not record the kernel
  version, so they cannot be compared.
- The investigation's own unknowns are listed in it.

## Reproducer

Edit the cmdline of the dev target, for example
`//test/qemu:xfstests_dev_native_test_ext4`, to

`xfstests_run=generic/130 xfstests_timeout=120 xfstests_native=1`

and run it with `--test_output=all`: the target passes even when the
test fails, and the line `xfstests: generic/130 fail` shows the result.
Without `xfstests_native=1` it runs through dcfs. It fails without dcfs.

## Decision (Brooks and Main, 2026-12-02; russ, 2026-12-02; Brooks, 2026-12-03)

Pinning is out (third_party/alpine/README.md). Brooks and Main proposed
listing generic/130 in `test/qemu/guest/xfstests.excluded` for every
file system. russ, 2026-12-02, via Brooks: "Please have an agent
investigate the generic/130 failure. If necessary we can exempt it only
until we move away from Alpine". That is permission for an exemption
only if necessary and only until the move, not a ruling that it stands.
The investigation (2026-12-03) found the cause in Alpine's musl. Brooks
judged the exemption necessary on 2026-12-03, on that finding, because
the cause is the guest's libc and not dcfs, and the Alpine package set
cannot be pinned (his message of that day: the exclusion stays "until
we leave Alpine", with the musl cause). The comment states the
condition. Row F1338 (docs/plan/followups/F1338.tsv, Saltzer's, the
choice of Alpine) lists it as a test to re-enable at the switch.

Open: dcfs keeps `O_APPEND` on the backing file it opens (investigation
(c)). Whether a write that asks for no append then appends when
passthrough is not granted is row F1348, owned by Ritchie; that row is
not in this tree.
