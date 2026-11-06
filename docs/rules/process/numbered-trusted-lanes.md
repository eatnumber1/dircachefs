---
id: rule-numbered-trusted-lanes
kind: local
mechanized: none
audience: [orchestrator, author]
strength: rule
section: numbered-trusted-lanes
order: 10
layout: block
title: Numbered, trusted lanes
index: foreman
index_order: 15
index_text: Lanes are persistent warm caches; work only in a numbered lane russ has trusted (1 to 26 today), with no checkout made for a step, branch or run (russ, 2026-10-31 and 2026-11-06).
---

**Lanes are persistent warm caches: work happens in the numbered lanes
`~/Sources/dircachefs/lanes/lane-N` that russ has trusted, and no checkout is
made for a step, a branch or a run** (russ, 2026-10-31: "why do you seem to
have ephemeral 'runs'? Is that ephemeral lanes? The point of lanes was to have
a warm Bazel cache."). Main then proposed no ephemeral worktrees (persistent
lanes, at most 3 warm checkouts per foreman) and a persistent `<lane>.gate` per
lane instead of releasing it every run; russ answered "Yes do 1 and 2". Main's
reading (2026-11-06): a foreman holds at most three numbered lanes at once, and
a fresh clone, a worktree or a suffixed copy such as `lane-15.s1` is a checkout
made for a run. Land's `<lane>.gate` is the one other checkout a lane has.

The trusted lanes are 1 to 26 today (russ, 2026-11-06: "I think the issue was
that you set up new lanes that I hadn't told Claude Code to trust yet. I just
told it to trust all lands through lane 26.", meaning lanes, and "I think
Claude's trust is based on the location of the .git directory."). A new lane
waits until russ has trusted it in person; nothing automates that trust
(`no-trust-gate-bypass.md`).

Why: foremen had made a fresh worktree per step, each with a cold Bazel output
base of about 900k inodes, which gave cold builds and three inode emergencies
before 2026-10-31. On 2026-11-06 new checkouts russ had not trusted denied
agents their permissions, and russ asked "How can we prevent these continued
deviations? This is the ~third time this has happened." Knuth's
`lane-15.s1` and `.s2` were the fifth case Main counted. Until a lane
allocator and a bash_guard check refuse an untrusted or extra checkout
(F594), the rule is applied from this file.
