# A large-tier pass at main, 2026-11-04

This is the record of exit item (2) of the moratorium exit (F297, russ,
2026-10-29): a real large-tier pass recorded at main. What "recorded at
main" means (Main, 2026-11-04): a note under `docs/plan/` with the head
commit, the exact command, the listed targets and their PASSED lines.
`tools/agents/large_tier.py` is gone with the large-tier merge bound (D1,
`748efc5d8`, the process cut of 2026-10-30); the ongoing detection is the
nightly `act` run once its trial passes (F412).

## Head and command

- Head: `816aa7a2d08bb704dff5b3f2594a3c0f005152f2` (origin/main, lane-3).
- Command, run from the lane through the gate by `test.sh`:
  `.github/ci/test.sh --sizes=large,enormous --shard=0/1 --local_test_jobs=1 --cache_test_results=no`
- Result: `Executed 11 out of 11 tests: 11 tests pass.` The exit status was 0.

## Listed targets

`test.sh --sizes=large,enormous --shard=0/1 --list` lists 11 targets, all
of size `large`, none `enormous`. It exits 0 with a non-empty listing; an
empty or failed listing fails the script (F299).

## PASSED lines

`test.sh` prints only the summary. The per-target lines come from
`bazel test --test_summary=short` over the same 11 targets straight after
the run, so every line is the cached result of that run:

```
//formal:interrupt_liveness_slots_test    (cached) PASSED in 485.0s
//formal:interrupt_muts2_test             (cached) PASSED in 231.0s
//formal:interrupt_nolock_test            (cached) PASSED in 253.4s
//formal:large_test                       (cached) PASSED in 1441.4s
//formal:nolock_test                      (cached) PASSED in 590.9s
//formal:small_coverage_test              (cached) PASSED in 748.4s
//test/qemu:bench_full_test               (cached) PASSED in 555.1s
//test/qemu:idle_long_test                (cached) PASSED in 632.6s
//test/qemu:stress_long_test_btrfs        (cached) PASSED in 104.3s
//test/qemu:stress_long_test_ext4         (cached) PASSED in 97.9s
//test/qemu:stress_long_test_xfs          (cached) PASSED in 103.4s
```

No failures.
