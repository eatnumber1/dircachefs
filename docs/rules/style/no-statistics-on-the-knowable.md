---
id: rule-no-statistics-on-the-knowable
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 1.12
order: 20
layout: bullet
title: No statistics on the knowable
index: code
index_order: 260
index_text: No statistical methods on things which can be known definitively; a system with no documentation or source may be probed and backed off (russ, 2026-10-23).
---

When a source states a behaviour, code must not use a statistical method for
the behaviour. When a document states a behaviour, code must not use a
statistical method for the behaviour. dcfs must not use a statistical method.
When code depends on a fixed fact, a test must pin the fixed fact.

<!-- background -->

**No statistical methods on things which can be known definitively**
(russ, 2026-10-23). The rules above hold because what a loop retries
around is knowable: the kernel's behaviour is in its source, SQLite's in its
documentation and code, so the event to wait on can be found and the loop
replaced. Where a system documents nothing and publishes no source (a
hosted service's undocumented quota, such as OpenCode Go's usage caps),
its behaviour can only be learned from observation, and a statistical
method (probing until refused, then exponential backoff) is the right
tool, not a defect. russ, 2026-10-23: "Because Go does not document its
behavior, and we don't have its source, we're forced to use statistical
methods instead." Before using one, check that the behaviour really is
unknowable (no documentation, no source, no authoritative model); say
so at the loop with its source; keep it out of dcfs itself, whose
dependencies are all knowable. And settle fixed facts ahead of time,
read varying facts at the moment of use, and probe only what has no
authoritative source (russ, 2026-10-23). A fact is fixed when it cannot
change over time or across paths, objects or calls (a kernel's
behaviour for a given call, recorded once as the kernel-facts tests
do); settle it once and act on it, eliding calls it says will fail,
which matters most when each call is slow. A fact assumed fixed is only
as durable as its test (russ, 2026-10-23: "if you think that X cannot
change in the kernel, that's a kernel fact that needs a test"): pin it
with a test that fails when it stops holding, a kernel fact in
`kernel_facts_test`, a library's in that library's tests here. A fact that varies (a
quota, a capability that differs between submounts) is not cached, but
an authoritative reading just before acting (a usage meter, a query)
still beats finding the limit by hitting it.
