# Abandoned work, 2026-10-30

russ, 2026-10-30: "Make sure any abandoned work makes it into a commit or
branch before deleting so that we can recover it if we ever want to."

The convention is the one in docs/plan/notes/paused-2026-10-26.md:
`keep-step-X` is a lane's committed branch, fetched into the main repository;
`keep-wip-X` holds uncommitted work or a stash, one commit each, on top of
`keep-step-X`; a `keep-*` ref is never force-updated. Code deleted from main
stays in main's history and needs no ref.

Each line gives the ref, its commit, and what it is.

- keep-step-F315-model cdcf43b1: F315 merge_ledger model (ledger writer vs
  clean main and stale records), 5 commits on b61dce2b; DeepSeek MERGE, not
  merged (superseded by moving the ledger out of the repo).
- keep-step-F316-model c19746f3: F316 tree-evidence model (outputs in the
  verified tree), work in progress, 4 commits on b61dce2b, unreviewed.
- keep-step-F307-model3 c7b7e5fd: F307 combined merge-gate model slice 3
  (sticky, confirm, twice, bisection bound), 5 commits on step-F306-model2;
  not merged (the large tier no longer gates).
- keep-step-F309-gate-model ab56cc19: F309 Bazel gate model, safety copy;
  still planned to merge with F237d.
- keep-step-i3-old e9d630f5: first image-slice-3 tests commit, on the older
  base.
- keep-step-i3-new-attempt 2afc90f3: failed rebase of I3 onto F289-C's main (a
  BUILD syntax error); superseded by keep-step-I3.
- keep-step-backup-P2-L 8f7ce889: the containment model branch before its
  rebase; the rebased version is merged.
- keep-wip-i3-stash-1 45871585: stash "I3 WIP (stopped for containment
  model)", uncommitted tracked I3 code.
- keep-wip-i3-stash-2 72245763: stash "I3 WIP untracked", with
  third_party/debian/lane_rootfs_sum_main.cc in third parent c28c462c.
- keep-step-I3 0b5b5c1c: image slice 3, the pinned Bazel 9.2.0 in the lane tar
  (dropped: bazelisk already pins it).
- keep-step-N-a 76befa83: dash, libc-bin and C.UTF-8 in the lane set, stacked
  on I3 (dropped with the image).
- keep-step-N-b 1f5825d3: containment model additions (repo-cache bind,
  BugNetworkFetch, gate slots, BugPrivateGateSlots).
- keep-step-N-c d0cdf329: launcher cache and gate-slots flags, refusals and
  the nested_bazel acceptance check (the gate-slots part is re-done on the
  host-root launcher).
- keep-step-F207-cov b2167fe0: coverage fix for F207's 164 uncovered lines
  (the code itself is being deleted).
- keep-step-P7-1 a34f85fc: pre-merge copy of the component-to-model registry,
  superseded by main.
- keep-wip-powerkill-diagnostics 7a0cb8b6: the five guest PROGRESS lines in
  test/qemu/guest/fault_power.sh used to reproduce fault_power_kill_test_xfs
  at 56302e77; not for merge.
