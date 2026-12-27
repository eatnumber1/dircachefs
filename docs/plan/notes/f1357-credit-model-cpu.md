# F1357: api_credit_model_test runs one test a shard

`//tools/agents:api_credit_model_test` (medium, timeout moderate: 300 s)
drives `api_credit` and `api_audit` through random sequences, and its six
tests ran in one Python process. Its verdict depended on host load, against
`docs/rules/style/load-agnostic-tests.md`: Bazel runs on the development
host, captured under `docs/plan/notes/` from 2026-11-21 to 2026-12-04, show
it passing in 68.2 s to 287.6 s (both 2026-11-21) and timing out at 300.5 s
(2026-11-22) and 300.1 s (2026-12-04).

Fewer sequences or shorter walks would weaken the test to make it faster,
which the [test-first rule](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/test-first.md) forbids, so the
same work is split across Bazel's shards rather than reduced.

## The change

The target has `shard_count = 6`, and the test binds the `load_tests` of
`tools/agents/testonly/test_shards.py`, which `bazel_gate_test` now binds
too: each shard runs the tests whose position in the sorted list is the
shard's index modulo the count, one test a shard here. No sequence, seed,
step or assertion changes, so the non-vacuity counts are checked over the
same runs as before. Splitting a test's seeds across shards would have split
those counts too, and a test a shard keeps the largest shard at about a third
of the whole.

## Failing first

With the inputs of this branch's base (the test, `api_credit`, `api_audit`
and `hermetic_home` as on main), the test timed out at 300 s alone in Bazel
on the development host on 2026-12-04 (`captures/timeout.log`). That run
was on lane 29's branch f1276-charges-branch at 1bb1d78ec, whose changes
reach none of the test's dependencies, so it ran main's test. Main ruled on
2026-12-04 that the timeout capture is this change's failing-first evidence
(row F1357).

```capture=docs/plan/notes/f1357-credit-model-cpu/captures/timeout.log
Executed 1 out of 1 test: 1 fails locally.
```

`test_first_tool` rejects the slice: the test passes at its first commit
as at its last, since the bug is its own dependence on load, which no
assertion can show without a time verdict.

## CPU time

The timings below were taken on 2026-12-04 on the development host,
outside Bazel. A scratch timer (`.review/f1357_cpu.py` in lane 29, outside
the repository; `captures/shards_cpu.log` prints its source above its
output) runs each test of the module and prints the process's user plus sys
time from `resource.getrusage` around it. CPU time moved with load on that
host too: the lagging-Console test took 9.3 s in one capture and 13.6 s in
the other, so the shares matter more than the seconds.

The base's six tests in one process (`captures/cpu_before.log`, run on a
copy of the test saved from 2effa5202):

```capture=docs/plan/notes/f1357-credit-model-cpu/captures/cpu_before.log
   50.2 s  total CPU (user plus sys)
```

Each shard as Bazel runs it, by `TEST_TOTAL_SHARDS` and `TEST_SHARD_INDEX`
(`captures/shards_cpu.log`): one test each, from 0.7 s to 16.8 s, the
largest the purchased-balance test, a third of the 50.2 s.

```capture=docs/plan/notes/f1357-credit-model-cpu/captures/shards_cpu.log
   16.8 s  total CPU (user plus sys)
```
