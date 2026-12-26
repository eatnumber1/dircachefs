---
id: rule-load-agnostic-tests
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 190
layout: bullet
title: Tests are load-agnostic
index: tests
index_order: 140
index_text: A test's verdict does not depend on host load or speed (russ, 2026-10-17: "in general for all our tests I'm interested in them being load-agnostic").
---

The verdict of a test must not depend on the load or the speed of the host. A
test must decide from a count of events or an event. A test may use a time
only as a hang guard. When the subject of a test is time, the test may wait
for a time.

<!-- background -->

**A test's verdict does not depend on host load or speed** (russ,
2026-10-17: "in general for all our tests I'm interested in them being
load-agnostic"). It counts events (syscalls, requests, I/O operations,
instructions retired), waits on events (`wait`, a pidfd, `testutil waitline`,
`waitmount`, `waitpath` or `waitexit`, a lock, a fifo read), and uses time
only as a hang guard that the harness sizes (`run-qemu.sh`'s allowance from
the target's budgets, Bazel's `timeout`): a guard that fires says the test
hung, never that it was slow. Not a verdict: a duration or a CPU time
compared with a bound, a `sleep` that stands in for an event (1.11), a
window of a fixed length the operations must fit in. CPU time is reported on
every run and never held: the same work takes more of it on a loaded host
(`test/qemu/README.md`, "CPU time of dcfs"). A check for CPU regressions
counts something load cannot move, such as instructions (row F1640; russ,
2026-12-22: "I think instruction counts or some other non-load-dependent
metric is my original intent anyway"). A test whose subject is time
itself (a clock that must pass a second boundary, an interval that must
elapse) may wait for time to pass, as its reason in
`tools/repo_shape_sleeps.txt` says; only a lower bound that load can
lengthen and never shorten. The wall-clock
allowance `run-qemu.sh` derives from a target's budgets stays as the hang
guard until the tests that need it are replaced by ones that do not depend
on load (russ, 2026-10-17: "Keep it until we replace with non-load-sensitive
tests."). A target's budget lines are re-measured together or not at all,
with one run count in the section header of the budget file (russ,
2026-10-17: "Agreed"). The census of the tests that still break this is
`docs/plan/notes/load-agnostic-tests-2026-10-17.md`.

**Time is only a hang guard** (russ, 2026-12-11: "A hang guard is not a
weakened test since a timeout does not test correctness."). On how the
guard is sized (russ, 2026-12-19, shown seven days of measurements:
"Limit class, sizes kept", which replaced his 2026-12-11 "One generous
limit"): a guest test keeps its `size`, and its `timeout` class comes from
its measurement, twice its worst passing run, in test/qemu/guest_limits.bzl.
A limit that fires says "hang suspected", never a failure.
Mechanically: the guest test macros set the class from that table and refuse a
`timeout`, and `repo_shape`'s `explicit_test_tier` asks a guest test for a
size and no timeout. A check that no guest script or test turns elapsed
time into a verdict (`guest_time_verdicts`) is in review and not on main.
