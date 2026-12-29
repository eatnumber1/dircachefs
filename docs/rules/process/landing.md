---
id: rule-landing
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
purpose: Main takes only what passed the whole gate on top of what is already there.
who: [everyone]
applies_when: A branch is ready to submit.
section: landing
order: 10
layout: block
title: How a range is submitted
index: process
index_order: 98
index_text: A range is a pull request that the merge queue tests and submits; anyone queues it once a reviewer has accepted it.
---

- A change must be a single commit on main.
- An author must submit a range through the merge queue.
- The merge queue must not submit a range that fails the presubmit check.
- Before an agent queues a code change, a reviewer must accept the code
  change.
- An agent may queue a pull request.
- Before an agent queues a change of the presubmit check, a reviewer must
  accept the change of the presubmit check.
- An author must not accept the change of the presubmit check of the author.
- Only russ may approve a submission without the merge queue.
- An agent may submit a range without the merge queue only with the approval
  of russ.

<!-- background -->

A range is submitted as one pull request, each change a commit of its own. (To
submit is what the project called to land, and the presubmit is what it called
the history gate, until russ, 2026-12-26: "gate -> presubmit", "land ->
submit".) The presubmit check is `//:presubmit` on GitHub, from
`buildbuddy.yaml`: the whole presubmit over the range, with its
builds and tests on BuildBuddy (`docs/ci.md`, "The presubmit"). When it is green
and the change is reviewed, anyone puts the pull request into the queue (russ,
2026-12-26: "anyone may") with the label `submit`. The label is for the cloud
threads, whose comments to a bot are not delivered as written (russ, 2026-12-26,
chose it over comments alone and over a queue that takes every pull request
whose check passes). No agent writes a comment to Mergify now that the label
works (russ, 2026-12-26: "Integration can post @mergifyio commands as me until
the tag is ready, and then not afterwards"; the tag is the label). `docs/ci.md`
says how a pull request that left the queue comes back. A push takes the pull
request out of the queue, and the job `take-off` that it starts takes the label
off, so after a push a reviewer's yes is needed again before anyone puts the
label back.

The queue tests the range on top of `main` and of the ranges ahead of it, and
submits its commits by a rebase, so their ids change. Nobody waits for a turn,
announces a submission or runs the presubmit again because `main` moved: the
queue does that.

A pull request holds only its own commits. One that also holds the commits of
another pull request, because it builds on them, passes the queue's test but is
not submitted: the queue gave those commits new ids on `main`, and GitHub, which
replays each commit of a rebase, can refuse the second copy (pull request 6,
2026-12-26). So changes that build on each other go in one pull request, or the
second is rebased and opened once the first is on `main`. No setting of the
queue takes this away while it submits by a rebase.

The presubmit judges the range once, not each commit (russ, 2026-12-12: "I
want to change how the gate works. A full stack should be tests-first, not
each commit"; and "Also, cached passes count"). So it is only as green as
main, and a test that fails intermittently on main is a red test on main
(russ, 2026-12-12: "I'll take your recommendation.").

The reviewer judges the `Weakens` and `Grows` lines ([who
judges](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/process/test-weakening.md)). A pull request runs its own
version of the presubmit check, so when it changes `.github`, `.mergify.yml`
or the presubmit, the reviewer looks for what the check would now let through,
even if the change is one line. The author is never that reviewer.

The presubmit on russ's machine no longer decides a submission. An author may
run it in a worktree before a pull request, to find a refusal sooner. It
decides again only when GitHub, Mergify or BuildBuddy is out for long and
russ lifts the ruleset and approves submitting without the merge queue for
that outage (russ, 2026-12-29: "ok to your suggestion"). Then any agent runs
the presubmit in a worktree at the tip, rebased on `main`, and submits from
the clean main checkout:

```bash
~/Sources/dircachefs/.git/hooks/history_gate \
    --record-in ~/Sources/dircachefs MAIN TIP
git -C ~/Sources/dircachefs merge --ff-only TIP
```

That agent pushes `main` once GitHub is back, before anything else is queued.
The guard refuses a range with no record of that presubmit. If it refuses,
`git stash` what it left in the main checkout, check that it is only the
change, and drop it.

Amend and squash freely before you submit.
