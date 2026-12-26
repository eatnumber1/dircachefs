---
id: rule-numbered-trusted-lanes
kind: local
mechanized: none
audience: [orchestrator, author]
strength: rule
purpose: russ, 2026-10-31: "The point of lanes was to have a warm Bazel cache."
who: [everyone]
applies_when: You need a checkout to work in.
section: numbered-trusted-lanes
order: 10
layout: block
title: Numbered, trusted lanes
index: process
index_order: 36
index_text: Lanes are persistent warm caches, with no ephemeral checkout for a step or run (russ, 2026-10-31); in Main's reading (2026-11-06) they are the numbered lanes russ has trusted, 1 to 200 as of 2026-11-18 (russ, 2026-11-18: "I created lanes 35-200"; Main reads that as russ trusting them in person, row F1105).
---

- When a machine has a lane, an agent must work in a trusted lane.
- When a machine has a lane, an agent must not create a checkout.
- Only russ may trust a lane.

<!-- background -->

**Lanes are persistent warm caches, and no agent works in an ephemeral
checkout made for a step or a run** (russ, 2026-10-31: "why do you seem to
have ephemeral 'runs'? Is that ephemeral lanes? The point of lanes was to have
a warm Bazel cache."; to Main's proposal of no ephemeral worktrees and
persistent lanes: "Yes do 1 and 2"). Main's reading (2026-11-06), in answer to
russ's "How can we prevent these continued deviations? This is the ~third time
this has happened.": the persistent lanes are the numbered lanes
`~/Sources/dircachefs/lanes/lane-N` that russ has trusted, and a fresh clone,
a worktree, a per-branch checkout or a suffixed copy such as `lane-15.s1` is a
checkout made for a run; `lane-19` is the one ruled exception (below).

The trusted lanes are 1 to 200 as of 2026-11-18. In Main's reading (row
F1105), russ made lanes 35 to 200 that day (russ, 2026-11-18: "I created lanes
35-200") with `~/bin/dcfs-new-lane`, a script only russ runs, which clones
each lane from the main checkout, sets its trust, and refuses inside a Claude
Code session, so making them was trusting them in person. Before that, russ
trusted lanes 27 to 34 (russ, 2026-11-18, asked by Main "Did you trust lanes
27 to 34?": "Yes") and all lanes through 26 on 2026-11-06 (russ, 2026-11-06:
"I think the issue was that you set up new lanes that I hadn't told Claude
Code to trust yet. I just told it to trust all lands through lane 26.", meaning
lanes, and "I think Claude's trust is based on the location of the .git
directory.").

The record of that trust is Claude Code's three per-lane flags in
`~/.claude.json`: `hasTrustDialogAccepted` (the folder trust dialog), and
`hasClaudeMdExternalIncludesApproved` and
`hasClaudeMdExternalIncludesWarningShown` (the approval of `CLAUDE.md`'s
imports from outside the directory). Main checked on 2026-11-18, after russ
re-applied the flags, that lanes 1 to 200 all carry all three (row F1105).

`lane-19` is the one ruled exception to the clones (Main's ruling, 2026-11-18,
row F1105). It is a git worktree of the main checkout, not a clone: Church
checked on 2026-11-19 (row F1105) that `git worktree list` in the main checkout
listed it and that
`git -C lanes/lane-19 rev-parse --path-format=absolute --git-common-dir`
named the main checkout's `.git`. So it shares the main checkout's refs, and a
git mistake there can move `main`. Main gave no reason with the ruling, and
this file does not record one.

A new lane waits until russ has trusted it in person; nothing an agent runs
automates that trust. A lane's holder is the
coordinator whose claim is open.

Why: foremen had made a fresh worktree per step, each with a cold Bazel output
base, which gave cold builds and three inode emergencies (Main's account,
2026-10-31: "Inodes hit emergencies 3 times; Main ordered cleanups, then made
it worse (expunging gate checkouts every run, which killed warm caches) before
asking why. Cause: ephemeral per-step worktrees, plus a leaked gate checkout
per path.").
On 2026-11-06 new
checkouts russ had not trusted denied agents their permissions, and Knuth's
`lane-15.s1` and `.s2` were the fifth case of an ephemeral checkout Main
counted. Until the checks of F601 refuse an untrusted or ephemeral checkout,
the rule is applied from this file.
