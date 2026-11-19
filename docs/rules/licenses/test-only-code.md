---
id: rule-test-only-code
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: gpl-no-linking
order: 20
layout: block
title: Test-only code is pinned and may be checked in
index: style
index_order: 586
index_text: Test-only code is pinned and may be checked in under any licence that allows distribution, as long as no GPL code reaches the dcfs binary; code with no licence or a restrictive notice stays out (russ, 2026-11-19: "Pin it, test-only.").
---

**Test-only code is pinned, and it may be checked into the repository under
any licence that allows distribution, as long as the linking rules hold: no
GPL code in the dcfs binary** (russ, 2026-11-19, on CrashMonkey for row F422:
"Pin it, test-only. For test-only things, make sure the repository's linking
rules are obeyed (no GPL code in the dcfs binary), but checking in other
licensed code into the repo is allowed."). Code that states no licence, or
that carries a restrictive notice, is not checked in: without a grant the
repository has no right to copy it. It is the general form of what
[GPL is never linked](/docs/rules/licenses/gpl-no-linking.md) settles for
xfstests and the other GPL software used but not linked: test-only code is
declared, never linked into a shipped binary and never in a release artifact.

The rule is applied per file, not per project. cthon04 is pinned like any
other test-only code, after an audit of each file: the files whose licence
allows distribution go in; `lock/tlock.c`, whose notice calls it a trade
secret, stays out, and so do the 131 files that state no licence (Main,
message 706).

Why: the same day russ first ruled cthon04 an exception, "test-only use in
guests, fetched dynamically and not checked into the repository for cthon04
specifically", then withdrew it under this rule: "Under that ruling, cthon04
can also get pinned" (Main, message 707). A fetch at test time leaves the
tests depending on a host that may change or vanish; a pin with a per-file
audit keeps them reproducible and keeps out exactly the files the repository
may not copy.

Mechanized in part: `//tools:gpl_link_test` (row F419) fails if GPL code
becomes a link input of a shipped binary, and `tools/licenses.json`
declares a licence for each external repository or path it walks. Neither
checks that a checked-in file's licence allows distribution, nor that
checked-in test-only code is used only by tests; review applies those
(`mechanized` lists only checks that enforce the whole rule, so it is
`none`). Test-only code links into no shipped binary, so the rule adds
nothing to the static-linking ledger (row F1073).
