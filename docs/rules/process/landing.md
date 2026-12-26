---
id: rule-landing
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
purpose: Sessions land side by side, so each has to know when main is about to move (russ, 2026-12-12).
who: [session, integration]
applies_when: A branch is ready to land.
section: landing
order: 10
layout: block
title: How a range lands
index: process
index_order: 98
index_text: A session rebases, runs the history gate, announces the landing and fast-forwards; nobody waits for a turn (russ, 2026-12-12).
---

- A change must be a single commit on main.
- An author must rebase a range on main before the history gate.
- When another range moves main, the author must repeat the history gate.
- A session may run the history gate without a turn.
- Before a session runs the history gate, the session must announce the range
  to each session.
- After a session moves main, the session must announce the new tip to each
  session.
- A session may land a range of another session.
- A worker must not move main.

<!-- background -->

The gate runs from the lane, at the tip:

```bash
~/Sources/dircachefs/.git/hooks/history_gate \
    --record-in ~/Sources/dircachefs MAIN TIP
```

It judges the range once, not each commit (russ, 2026-12-12: "I want to change
how the gate works. A full stack should be tests-first, not each commit"; and
"Also, cached passes count"). It runs the range checks, whose refusals say what
to do, then the tests at TIP with `--keep_going`; a result Bazel serves from its
cache is a pass. So the gate is only as green as main, and a test that fails
intermittently on main is a red test on main (russ, 2026-12-12: "I'll take your
recommendation.").

Nobody waits for a turn (russ, 2026-12-12: "Yes dropping the exclusive landing
turn is acceptable."). What another landing did not touch comes from the cache
when the gate runs again. A session whose pass was voided this way may send
"next: TIP"; the others still gate, and may stack on that tip, but fast-forward
only after its tip line.

A session may land other sessions' ready branches too, stacked and gated as one
range (russ, 2026-12-10). It moves main with `git merge --ff-only` from a clean
main checkout, whose guard refuses a range the gate has not passed. A refused
fast-forward leaves the refused change in the main checkout: `git stash` it
(`bash_guard` refuses `git reset --hard` on a dirty tree), check that it is only
your change, and drop it.

Amend and squash freely before the landing.
