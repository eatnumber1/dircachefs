---
id: rule-test-only-code
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: gpl-no-linking
order: 20
layout: block
title: Test-only code of any licence may be checked in
index: style
index_order: 586
index_text: Test-only code is pinned and may be checked in under any licence, as long as the linking rules hold (no GPL in the dcfs binary); cthon04 alone is fetched, never checked in (russ, 2026-11-19: "Pin it, test-only.").
---

**Test-only code is pinned, and it may be checked into the repository under
any licence, as long as the linking rules hold: no GPL code in the dcfs
binary** (russ, 2026-11-19, on CrashMonkey for row F422: "Pin it,
test-only. For test-only things, make sure the repository's linking rules are
obeyed (no GPL code in the dcfs binary), but checking in other licensed code
into the repo is allowed."). It is the general form of what
[GPL is never linked](/docs/rules/licenses/gpl-no-linking.md) settles for
xfstests and the other GPL software used but not linked: test-only code is
declared, never linked into a shipped binary and never distributed.

**One exception: cthon04** (russ, 2026-11-19: "test-only use in guests, fetched
dynamically and not checked into the repository for cthon04 specifically"). Its
licence is unsettled, and its `lock/tlock.c` carries a trade-secret notice
(Main, message 705), so it is fetched when the guests run it and no copy of it
enters the repository.

Mechanized in part: `//tools:gpl_link_test` (row F419) fails if GPL code
becomes a link input of a shipped binary, and `tools/licenses.json`
declares a licence for each external repository or path it walks. Neither
checks that cthon04 stays out of the repository, nor that checked-in
test-only code is used only by tests; review applies those (`mechanized`
lists only checks that enforce the whole rule, so it is `none`). Test-only
code links into no shipped binary, so neither ruling adds to the
static-linking ledger (row F1073).
