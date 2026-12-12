---
id: rule-test-first
kind: local
mechanized: [//tools:history_gate_test, //tools:test_first_test]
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

The commit that adds the test may carry the capture of its failure and the
change's own follow-up row (Main's ruling, 2026-12-06,
`docs/plan/followups/F1381.tsv`, not russ's words: "a tests-only commit adds
the test and changes no behaviour, so the red shows against the code before
the fix. A capture of that red, and the change's own followups row, change
no behaviour."; "Nothing else is newly allowed"). Which files those are is
the Concierge's reading, 2026-12-06, not Main's or russ's words, and it is
what `tools/test_first.cc` accepts: a capture is a file of
`docs/plan/notes/NAME/captures/` whose header records an exit status other
than 0 (one kept elsewhere is refused here), and the
change's own row is the one its subject names as its owner: `F<n>: ` at its
start, or right after `plan: `, `process: `, `notes: ` or `agents: `
([commit subject](/docs/rules/style/commit-subject.md)).

**A stack is judged once** (russ, 2026-12-12: "I want to change how the
gate works. A full stack should be tests-first, not each commit"; and
"Also, cached passes count"). The history gate (`tools/history_gate.sh`)
judges a range BASE..TIP once: BEFORE, the test files the range adds or
changes, as TIP has them, are put on BASE's code and the tests they own
must fail there; AFTER, at TIP, the whole tree's tests run through Bazel
and all pass, a result Bazel serves from its cache counting as a pass.
The commits may come in any order and none need build or pass alone.
BEFORE is skipped only if every code commit carries
`No-behaviour-change:`; `Fixes-test:`, `Weakens:` and `Russ-approved:`
count wherever in the range they appear; `Local-tests-deferred:` applies
to the range only if every commit of it carries it (russ, 2026-12-12:
"Every commit in the stack needs the trailer"). AFTER keeps going past a
failure (`--keep_going`), so one attempt caches every pass and names
every failure; the gate is then only as green as main (russ, 2026-12-12,
asked to accept that: "I'll take your recommendation."), and a test that
fails intermittently on main is a red test on main and is fixed first.

**A gate exemption for moving tests off this machine** (russ, 2026-12-11:
"Yes. The trailer does not need my approval per commit, but only covers
this work to move tests off of local." And: "Yes though, I am granting a
gate exemption to work that moves tests off of local. The gate is *WAY* too
slow, and we need to fix that ASAP."). The trailer is
`Local-tests-deferred: <reason>`. It covers only work that moves tests off
local, and needs no approval of russ's per commit. The history gate
(`tools/history_gate.sh`) refuses it on a commit that changes anything
under `dcfs/`, whose reason names neither `no-remote-exec` nor a need, or
that changes nothing under `test/qemu/` or `third_party/linux/`; it leaves
the tests tagged `no-remote-exec` out of the range's BEFORE and AFTER
runs and prints them, if every commit of the range carries it; the named
tree checks are not left out. Each commit that carries it meets the
refusals above as stated, except that, for a commit that changes neither
code nor tests (docs or rows only), the change under `test/qemu/` or
`third_party/linux/` is not asked for: it needs the trailer with a
reason naming a need. (That is Mechanization's reading of "every
commit"; russ may correct it.) The tests left out are run on main after
the landing, and a red one is fixed first.
