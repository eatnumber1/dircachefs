---
id: rule-every-finding-blocks
kind: local
mechanized: none
audience: [author, orchestrator, correctness, style-review, fact-check, rules]
strength: rule
section: track-review-findings
order: 20
layout: bullet
title: Every finding blocks
index: process
index_order: 551
index_text: A review writes findings and remarks only, with no grades and no verdict; every finding (a rule broken, a defect in behaviour, or a comment the reviewer marks blocking) blocks and carries its fix, a remark blocks nothing and never names a broken rule, and the tooling derives MERGE exactly when there are no findings (russ, 2026-11-12 and 2026-11-13).
---

**Every finding blocks: a review writes findings and remarks, with no grades
and no verdict** (russ, 2026-11-12, relayed by Main: "I agree though severity
should be binary, but I'm not sure there should ever be any non-blocking
comments."; "Remember, english is code for AIs. Naming matters."; on the
correctness and style seats: "correctness and style are different"; and
2026-11-13: "Remarks are permitted if the reviewer decides that they are
non-blocking, but only if they are not violations of a rule", "Blocking
non-rule comments are permitted too", "blocking non-rule comments are
candidates for things we maybe should make into a rule"). Main's wording
(2026-11-12 and 2026-11-13, messages 449 and 468):

- The only two words are finding and remark. No grade is written (blocker,
  must, should, nit, severity, suggestion, optional, advisory).
- A finding is a rule the change breaks, a defect in behaviour (code that
  does not do what its contract, its test or the backing says; Main's ruling
  for the screens, 2026-11-13, row F872), or a comment the reviewer marks
  blocking. Every finding blocks and carries its fix, on one line of three
  fields separated by ` | ` and no leading word: file:line (the file alone
  where the finding has no line, such as a missing test), then the rule it
  breaks, the wrong behaviour or the comment, then the fix. A blocking
  comment no rule covers is a candidate rule.
- A remark is a comment the reviewer decides does not block. It never names
  a broken rule and needs no fix: `remark | file:line | the remark`.
- The reviewer states no verdict. The tooling derives it: MERGE exactly when
  the review has no findings (`review_verdict.py record` and `slice_score.py`
  alike). A review with neither findings nor remarks is the single line
  `none`.
- A tree that applies exactly a round's fixes is recorded as FIXES-APPLIED
  once the reviewer of record, in a delta read, checks every fix against its
  finding and reviews every line changed since the reviewed tree, because a
  fix can bring a new defect. A change that is not one of the fixes needs a
  full round. FIXES-APPLIED replaces NITS-FIXED, and MERGE-AFTER-FIXES is
  retired.
- Correctness and style stay separate seats, each held to this rule.

(Church's readings:)
- Praise goes in the verified-correct list above the findings block, never
  in the block.
- The orchestrator weighs a blocking comment no rule covers as a candidate
  rule and brings russ only what will recur and no rule settles.
- Until row F902 lands, a deciding run's brief asks for one last line that
  copies the block, not a verdict: `VERDICT: FIX` when the block holds any
  finding line, `VERDICT: MERGE` only when it holds none, because
  `review_verdict.py record-run` reads it. F902 first makes `record-run`
  refuse a report whose line disagrees with its block; until then the
  orchestrator compares them for every deciding run before the branch
  lands. A screen brief never asks for the line.
- A screened review that grades (a grade word, a VERDICT line, a label in
  capitals before a path) is refused. On a keyed positive a refused review
  is a miss, counted apart as refused reviews: it has come and can never
  hit, and left open it would let a model that grades every answer run its
  whole chain. On a clean unit, with no defect to miss, it leaves the unit
  unanswered (Church, 2026-11-13, F903).

(Knuth's reading, 2026-11-16, F903:)
- A finding written without its fix still blocks: the missing fix is the
  reviewer's slip and never turns a finding into a remark; the author writes
  the fix, and the finding is answered like any other (fixed, declined or
  question).

Why: on 2026-11-12 Argon found two planted bugs, filed them as "nit" and said
MERGE, and no document defined the grades. On the corpus-3 screen the same
happened to keyed bugs that other models found: 2 of Argon's 24, 2 of
ERNIE's 26, 2 of inkling's 34, 1 of Qwen-27b's 15 and 1 of MiniMax-M3's 23
(Knuth, 2026-11-13). A grade gives a reviewer a way to find a bug and still
pass the change.
