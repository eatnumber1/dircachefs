---
id: rule-identical-line-rebases
kind: local
mechanized: none
audience: [author, orchestrator, correctness, style-review, rules]
strength: rule
section: reviewed-slices
order: 25
layout: block
title: Verdicts that carry over a rebase with identical lines
index: process
index_order: 103
index_text: Land carries every recorded verdict across a rebase that had no conflict, whose added and removed lines are byte-identical to the reviewed tree's and whose presubmit is green (russ, 2026-12-03: "Accept identical-line rebases"; row F1328); any conflict or changed line needs a review of the new tree, and until row F1328's clause is built the carries the tools already make stand.
---

**A rebase with identical lines keeps its verdicts** (russ, 2026-12-03,
relayed by Main, row F1328: "Accept identical-line rebases", answering
whether land should accept a rebased branch without a new review when its
added and removed lines are byte-identical to the reviewed ones). The shape
is Main's ruling of 2026-12-03 (row F1328), not russ's words: land carries
every verdict recorded on the reviewed tree to the rebased tip when

1. the rebase had no conflict;
2. the branch's added and removed lines, compared as `git diff -U0` gives
   them (a patch-id taken without context), are byte-identical to the
   reviewed tree's; and
3. land's presubmit on the rebased tip is green.

A rebase with a conflict, or with any added or removed line changed, still
needs a review of the new tree, as
[reviewed slices](/docs/rules/process/reviewed-slices.md) 3a says. Land
prints each verdict it carried, the tree it was recorded on and why it
carried. Why (Main's account, 2026-12-03, row F1328): a rebase that moves
only main's lines around the branch's costs every seat a round today, and two
of the Concierge's three lands on 2026-12-03 were refused that way.

This carry joins the two that
[review-seat scheduling](/docs/rules/process/review-seat-scheduling.md)
lists (a recorded rebase, a mechanical carry) and differs from them in what
it compares: the mechanical carry also asks that main's change touch no line
within the three context lines of the branch's hunks, and `--rebased-from`
compares a patch-id taken with its context; this one compares the changed
lines alone and asks a green presubmit instead. Hopper builds it in land and
`tools/agents/review_verdict.py`, first of row F1328's clauses (Main,
2026-12-03). Until it is built, those two carries are the only ones, and a
rebase they refuse needs a review of the new tree.
