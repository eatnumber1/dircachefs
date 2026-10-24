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
