---
id: rule-test-first
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 10
layout: bullet
title: Test first
slice: [tests, evidence]
index: tests
index_order: 10
index_text: Test first: write the test, show it failing on the current code, then fix; never weaken a test to make it pass.
---

**Test first.** Write the test, run it on the unchanged code, quote the
failure in the commit message, then fix. Never weaken a test to make it
faster or pass (`AGENTS.md`).

The commit that adds the test changes no behaviour, so that the test fails
against the code as it was. It may carry the capture of that failure, a file
of `docs/plan/notes/NAME/captures/` whose header records an exit status other
than 0 ([evidence from captures](/docs/rules/process/evidence-from-captures.md)
says what a capture is; a capture kept elsewhere is refused here), and
the change's own follow-up row, the one its subject starts with: neither
changes behaviour, and `tools/test_first.cc` accepts both and no other file
that is not a test file (Main's ruling, 2026-12-06,
`docs/plan/followups/F1381.tsv`, not russ's words).
