---
id: rule-landing
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
purpose: Main takes only what passed the whole gate on top of what is already there.
who: [session, integration]
applies_when: A branch is ready to land.
section: landing
order: 10
layout: block
title: How a range lands
index: process
index_order: 98
index_text: A range lands as a pull request that the merge queue tests and lands; anyone queues it once a reviewer has accepted it.
---

- A change must be a single commit on main.
- An author must land a range through the merge queue.
- The merge queue must not land a range that fails the landing check.
- Before an agent queues a code change, a reviewer must accept the code
  change.
- An agent may queue a pull request.
- Before an agent queues a change of the landing check, a reviewer must accept
  the change of the landing check.
- An author must not accept the change of the landing check of the author.
- Only russ may approve a landing without the merge queue.

<!-- background -->

A range lands as one pull request, each change a commit of its own. The
landing check is the job `landing` of `.github/workflows/landing.yml`: the
whole history gate over the range, on GitHub, with its builds and tests on
BuildBuddy (`docs/ci.md`, "Landing"). When it is green and the change is
reviewed, a comment by anyone puts the pull request into the queue (russ,
2026-12-26: "anyone may"):

```text
@mergifyio queue
```

The queue tests the range on top of `main` and of the ranges ahead of it,
and lands its commits by a rebase, so their ids change. Nobody waits for a
turn, announces a landing or gates again because `main` moved: the queue
does that.

The gate judges the range once, not each commit (russ, 2026-12-12: "I want
to change how the gate works. A full stack should be tests-first, not each
commit"; and "Also, cached passes count"). So it is only as green as main,
and a test that fails intermittently on main is a red test on main (russ,
2026-12-12: "I'll take your recommendation.").

The reviewer judges the `Weakens` and `Grows` lines ([who
judges](/docs/rules/process/test-weakening.md)). A pull request runs its own
version of the landing check, so when it changes `.github`, `.mergify.yml` or
the gate, the reviewer looks for what the check would now let through, even if
the change is one line. The author is never that reviewer.

The gate on russ's machine no longer decides a landing. An author may run it
in a lane before a pull request, to find a refusal sooner. It decides again
only when GitHub, Mergify or BuildBuddy is out for long and russ lifts the
ruleset. Then Integration runs the gate in a lane at the tip, rebased on
`main`, and lands from the clean main checkout:

```bash
~/Sources/dircachefs/.git/hooks/history_gate \
    --record-in ~/Sources/dircachefs MAIN TIP
git -C ~/Sources/dircachefs merge --ff-only TIP
```

It pushes `main` once GitHub is back, before anything else is queued. The
guard refuses a range with no record of that gate. If it refuses, `git stash`
what it left in the main checkout, check that it is only the change, and drop
it.

Amend and squash freely before the landing.
