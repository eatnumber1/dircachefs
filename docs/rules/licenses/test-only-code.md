---
id: rule-test-only-code
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: gpl-no-linking
order: 20
layout: block
title: Third-party test-only code may be checked in
index: style
index_order: 586
index_text: Third-party test-only code may be checked into the repository, still pinned, as long as no GPL code reaches the dcfs binary (russ, 2026-11-19: "checking in other licensed code into the repo is allowed"); in Main's reading (2026-11-19, row F1133) its licence must allow distribution, and code with no licence or a restrictive notice is not checked in.
---

**Third-party test-only code may be checked into the repository, as long as
the linking rules hold: no GPL code in the dcfs binary** (russ, 2026-11-19, on
CrashMonkey for row F422: "Pin it, test-only. For test-only things, make sure
the repository's linking rules are obeyed (no GPL code in the dcfs binary),
but checking in other licensed code into the repo is allowed."). In Main's
reading (2026-11-19, row F1133), the licence must allow distribution, and code
with no licence or a restrictive notice is not checked in, since without a
grant the repository has no right to copy it.

It is an exception, for test-only code, to two rules that otherwise hold:
[third-party code is fetched
by Bazel](/docs/rules/style/third-party-by-bazel.md)
and `docs/plan/decisions.md`'s "third-party source is not checked in unless
unavoidable". Checked-in code is still pinned: it is a copy of a named
upstream at a named version, as `tools/carried_copies.txt` records one. It is
the general form of what
[GPL is never linked](/docs/rules/licenses/gpl-no-linking.md) settles for
xfstests and the other GPL software used but not linked: test-only code is
declared and never linked into a shipped binary.

The rule is applied per file, not per project: a file whose licence does not
allow distribution stays out even when the rest of its project goes in.

Why: the same day, russ had first ruled cthon04 an exception, "test-only use
in guests, fetched dynamically and not checked into the repository for cthon04
specifically", and in Main's report (row F1133) withdrew it under this rule:
"Under that ruling, cthon04 can also get pinned". Row F1133 records the
cthon04 audit that the per-file reading asks for.

A checked-in third-party copy declares its licence in `tools/licenses.json`,
as [GPL is never linked](/docs/rules/licenses/gpl-no-linking.md) (russ,
2026-11-01) requires of every external repository or target, with an entry
per target or file where the copy mixes licences: without its own entry a
file resolves to the longest matching prefix, and a GPL file under a
permissive prefix, or under the repository's own `@@//` entry, would pass the
link check below.

Mechanized in part: `//tools:gpl_link_test` (row F419) fails if declared GPL
code becomes a link input of a shipped binary. `tools/repo_shape.py`'s
`spdx_licenses` requires an SPDX header on every file we wrote and holds each
headed file's licence to `tools/licenses_allowed.txt`, a GPL or LGPL one only
with role test-only; but it skips the unmodified copies of
`tools/carried_copies.txt`, which is what a checked-in pin is, and the
manifest requires a row only for C and C++ sources (`CARRIED_INVENTORIED`).
Row F1140 is to give the manifest a licence column checked against
`tools/licenses_allowed.txt` and against the copy's `tools/licenses.json`
entry, and to widen the required inventory to the files a pin brings;
`mechanized` will name `//tools:repo_shape_test` once it lands. Until then
review checks that a checked-in file's licence allows distribution, that it
has its `decl` entry, and that it is used only by tests. Test-only code links
into no shipped binary, so the rule adds nothing to the static-linking ledger.
