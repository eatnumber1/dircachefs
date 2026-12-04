# F1357: api_credit_model_test runs one test a shard

`//tools/agents:api_credit_model_test` (medium, timeout moderate: 300 s)
drives `api_credit` and `api_audit` through random sequences, and its six
tests ran in one Python process. Its verdict depended on host load, against
`docs/rules/style/load-agnostic-tests.md`: the captures under
`docs/plan/notes/` show it passing in 68.2 s to 287.6 s and timing out at
300.1 s and 300.5 s. Main put the row ahead of F1276's charges slice on
2026-12-04 (message 1299).

The first fix bounded the work: fewer sequences, shorter walks. That
weakened the test to make it faster, which the
[test-first rule](/docs/rules/style/test-first.md) forbids. Main withdrew
it (2026-12-04, message 1300, Main's, not russ's words): "Restore SEQUENCES
100, lagging() 400 and stale() 60, and set shard_count on the target so
Bazel splits the same sequences and seeds across shards (TEST_SHARD_INDEX
and TEST_TOTAL_SHARDS), each well inside its timeout". That branch is kept
at `refs/keep/f1357-credit-model-cpu/pre-shard-8f6bd7afb`.

## The change

The target has `shard_count = 6`, and the test's `load_tests`, as
`bazel_gate_test`'s, runs in each shard the tests whose position in the
sorted list is the shard's index modulo the count: one test a shard. No
sequence, seed, step or assertion changes, so the non-vacuity counts are
checked over the same runs as before. Splitting a test's seeds across
shards would have split those counts too, and a test a shard keeps the
largest shard at about a third of the whole.

## Failing first

With the inputs of this branch's base (the test, `api_credit`, `api_audit`
and `hermetic_home` as on main), the test timed out at 300 s alone, at load
average 25 on 8 CPUs (`captures/timeout.log`). That run was on lane 29's
branch f1276-charges-branch at 1bb1d78ec, whose changes reach none of the
test's dependencies, so it ran main's test. At this branch's base, at load
13, it passed in 191.7 s (`captures/base_pass.log`). Main ruled the timeout
capture is this change's failing-first evidence (message 1300).

```capture=docs/plan/notes/f1357-credit-model-cpu/captures/timeout.log
Executed 1 out of 1 test: 1 fails locally.
```

```capture=docs/plan/notes/f1357-credit-model-cpu/captures/base_pass.log
Executed 1 out of 1 test: 1 test passes.
```

`test_first_tool` rejects the slice: the test passes at its first commit
as at its last, since the bug is its own dependence on load, which no
assertion can show without a time verdict.

## CPU time

A scratch timer (`.review/f1357_cpu.py` in lane 29, outside the
repository; each capture prints its source above its output) runs each
test of the module and prints the process's user plus sys time from
`resource.getrusage` around it. CPU time moved with load on this host too,
by up to half between runs, so the shares matter more than the seconds.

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

## The sharded run

All six shards pass, each running one test, the slowest in 29.3 s at load
5 (`captures/sharded.log`).

```capture=docs/plan/notes/f1357-credit-model-cpu/captures/sharded.log
Executed 1 out of 1 test: 1 test passes.
```
