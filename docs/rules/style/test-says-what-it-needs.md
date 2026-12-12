---
id: rule-test-says-what-it-needs
kind: local
mechanized: none
audience: [author, style-review, orchestrator]
strength: rule
section: 2
order: 240
layout: bullet
title: A test says what it needs, not where it runs
index: tests
index_order: 330
index_text: A guest test declares what it needs from its environment, an environment declares what it provides, and where a test runs follows from that; no test is forced local for its own sake (russ, 2026-12-11).
---

**A guest test declares what it needs from its environment; an environment
declares what it provides; where a test runs follows from the two.** The
decision of 2026-12-11. On the CPUs a test gets, russ: "Drop them to one
CPU, except for tests which can leverage multiple cores to run faster or
ones where behavior may differ. For those, just stop forcing them local."

Today (on main) a test that must stay on this machine carries Bazel's
`no-remote-exec` tag, and two checks keep the tag honest:
`//tools:no_remote_exec_accel_test` and
`//tools:no_remote_exec_budgets_test` (`test/qemu/README.md`, "Under
`--config=remote`"). The needs list, `test/qemu/test_needs.txt`, and its
check are in review and not on main.

**Mechanically:** none yet for the rule itself; the two checks above cover
the tag only.
