---
id: rule-guest-script-line-protocol
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 140
layout: bullet
title: Guest script line protocol
index: tests
index_order: 300
index_with: test-against-minimum-kernel
---

A guest script must print a `TEST` line for each check. When a check fails,
the guest script must exit with `1`.

<!-- background -->

**Guest scripts** (`test/qemu/guest/*.sh`, section 4): one line per check,
`TEST <name> PASS`, `TEST <name> FAIL (<why>)` or `TEST <name> SKIP
(<why>)` (`lib.sh:17-19`; names lower case with hyphens: 768 vs 0
underscores); a FAIL sets `FAILED=1`; the script ends `exit "$FAILED"`.
There is no `DISABLED` state. Shared helpers are in `lib.sh`
(`start_daemon`, `restart_daemon`, `drop_caches_quiesced`,
`backing_fstype`, `sectors_read`). "Served from the cache" is checked by
dropping every kernel cache and comparing the backing device's sectors
read before and after (`check_cold`, `write.sh:101`; `warm-metadata-vdb`
in `copy_test.cc`). A test about filesystem-dependent behavior is a
`qemu_test_matrix` (ext4, xfs, btrfs) and branches on `backing_fstype`
only for a genuine per-filesystem difference.
