---
id: rule-no-retry-loops
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 1.12
order: 10
layout: block
title: No retry loops
index: code
index_order: 250
index_text: No retry loops (russ, 2026-10-10: "if you think one is necessary, come to me").
---

No retry loops: an operation that failed is reported, not tried again. A retry
loop needs russ's approval, recorded as
`retry loop approved, russ, YYYY-MM-DD: why` in a comment at the loop and in
`docs/plan/log.md`; repo_shape:waiting_loops refuses a loop that sleeps or
counts attempts without one.

<!-- background -->

russ, 2026-10-10: "no retry loops. I understand they may sometimes be
necessary, but if you think one is necessary, come to me."

- **An operation that failed is reported, not tried again.** A retry loop
  (an attempt counter, "try again on EAGAIN/EINTR/EBUSY/ERANGE", a wrapper
  that repeats a syscall or a transaction until it succeeds) hides the
  cause of the failure, turns a bug into a slowdown, and is the no-timers
  rule (1.11) in another shape: a retry budget is a timer counted in attempts
  instead of seconds. Prefer waiting on the event that makes a second attempt
  succeed (a lock, a `wait`, a read with no timeout), reporting the failure
  with the errno the kernel should see (`EAGAIN` once, `EINTR` once), or a
  design in which the first attempt cannot fail that way.
- **A retry loop is added only with russ's approval, case by case.** Say what
  fails, why it cannot be waited on and what bounds the loop; record the
  approval in a comment at the loop that names it ("retry loop approved,
  russ, YYYY-MM-DD: ...") and in `docs/plan/log.md`. The same holds for a
  loop proposed by a reviewer or an agent: the agent stops and reports, it
  does not add one.
- **Mechanically**, `tools/repo_shape.py` (`waiting_loops`) reports, in Python
  (read with `ast`), shell and C and C++ (scanned: a comment is not in an AST,
  and the approval is a comment), each loop that calls `sleep` in its own body
  or counts attempts: a `while` that compares a variable named for attempts,
  retries or tries, a `for` over `range` or `count` with one, a C++ `for`,
  `while` or `do` header that steps or compares one. The loop is excused by a
  comment inside it or directly above it that says one of:
  `retry loop approved, russ, YYYY-MM-DD: why` (the approval above);
  `unknowable: SOURCE` (the source that shows the behaviour has no
  authoritative model; see
  [no statistics on the knowable](/docs/rules/style/no-statistics-on-the-knowable.md));
  or, for a loop that sleeps and never for one that counts attempts,
  `cannot signal: WHAT` and what the interval bounds (the permitted timeout of
  [no timers](/docs/rules/style/no-timers.md): the thing waited for cannot
  signal). A sleep in a guest script that `tools/repo_shape_sleeps.txt`
  counts belongs to that list, which only shrinks, and is not reported twice.
  The unexcused loops of the tree when the check was switched on are counted
  per file in `tools/repo_shape_waiting_loops.txt`, which only shrinks; any
  other fails `//tools:repo_shape_test`.
