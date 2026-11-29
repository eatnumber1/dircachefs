---
id: rule-pace-claude-quota
kind: local
mechanized: //tools/agents:admission_test
audience: [orchestrator]
strength: rule
section: pace-claude-quota
order: 10
layout: bullet
title: Quota: each pool is spent along its line
index: process
index_order: 640
index_with: live-quota-readings
---

**Each pool is spent along its line, and that is the whole quota rule**
(russ, 2026-11-29: "I want you to redesign our quota spend regime. Look to
achieve the goals with the simplest approach possible."; of this design:
"For the quota redesign details and the visibility change, I approve it.").
Quota is spent, never saved (russ, 2026-11-14: "I'm not asking you to save
quota. I'm asking you to spend it well."), and free and paid pools are the
same kind of thing (russ, 2026-11-14: "I view both free pools and paid
pools as the same kind of perishable quotas, just with different
windows.").

Admission (`tools/agents/admission.py check`, whose rule is its
`quota_refusal`) reads each pool's meter and nothing else:

- **A pool with a window of a week or more has a line**: 99% by the share
  of its window gone. A worker's job is admitted while the pool's latest
  reading is at or under the line.
- **Work that other work waits on is admitted up to 10 points over the
  line**: a coordinator's turn, so that coordinators can still send work
  to the other pools when their own pool is a little over, and a deciding
  review, because a change in flight is worth nothing until it lands and
  it lands on a review (russ, 2026-11-29, asked whether review seats
  have the allowance: "It's your design. Should we allow it?"). The
  allowance is bounded, so it is no exemption: past it, a turn and a
  review wait like any job. russ's own use is never judged; it shows on
  the meter, and the project gives way.
  Until the Claude week's reset on 2026-12-04 the allowance is 30 points
  (russ, 2026-11-29: "We can raise it for just this week"); then it is
  10 again (`RAISED_ALLOWANCE`).
- **A shorter window (five-hour, daily) is not paced**: it admits until
  its reading says it is used up.
- **Nothing is exempt.** An outage and a dispatching turn are judged
  like any job, and a second review that no landing waits on has no
  allowance. Nothing is reserved, no job's cost is
  estimated, and nothing is held for later work. What runs when the line
  is crossed finishes; the line is cumulative, so spending over it now is
  a longer wait later.
- **Each pool is judged alone.** A pool whose meter cannot be read refuses
  its own jobs and no other pool's.

A refusal says how far over the line the pool is, when it opens, and which
pools are open now. When your pool is refused, send the work to an open
pool through the model chain's pick; do not wait for the refused one.

A pool's concurrency limit and
[one screen at a time](/docs/rules/process/one-screen-per-unchained-pool.md)
still apply; they are not quota. The line's end, the allowance and the
length of a stale reading are the constants above `quota_refusal`.
A pool's `line_offset` in `~/.config/dcfs/pools.toml` moves its line by
that many points for every job, up or down, from the next check on; it is
russ's to set, and nobody else's.
A coordinator's turn costs its whole context on every tool call, and a
worker's step costs a small one, often on another pool: hands-on work
belongs to workers ([delegate down](/docs/rules/process/delegate-down.md)).
