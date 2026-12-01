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

- **A `weekly` or `monthly` pool has a line**: 99% by the share of its
  window gone. The window is the pool's `period_hours`, else its
  `window_days`, else a week or 30 days. A worker's job is admitted while
  the pool's latest reading is at or under the line.
- **Work that other work waits on is admitted up to 10 points over the
  line**: a coordinator's turn, so that coordinators can still send work
  to the other pools when their own pool is a little over, and a deciding
  review, because a change in flight is worth nothing until it lands and
  it lands on a review (russ, 2026-11-29, asked whether review seats
  have the allowance: "It's your design. Should we allow it?"). The
  allowance is bounded, so it is no exemption: past it, a turn and a
  review wait like any job. russ's own use is never judged; it shows on
  the meter, and the project gives way.
  Until 2026-12-04T08:00Z (the Claude week's reset) the allowance is 30
  points on every pool with a line (russ, 2026-11-29: "We can raise it
  for just this week"); then it is 10 again (`RAISED_ALLOWANCE`).
  The line plus the allowance and any `line_offset` never passes the
  line's end (99%), so near a reset the allowance is smaller.
- **Any other pool (session, daily, credit, one with
  `window_seconds = 0`, or one whose latest reading of its current window
  names no reset) is not paced**: it admits until its reading says it is
  used up.
- **Nothing is exempt.** An outage and a dispatching turn are judged
  like any job, and a second review that no landing waits on has no
  allowance. No quota is reserved, no job's cost is estimated, and
  nothing is held for later work (a reservation holds only a pool's
  concurrency slot and, on a pool no chain draws, its place for one
  screen). What runs when the line
  is crossed finishes; the line is cumulative, so spending over it now is
  a longer wait later.
- **Each pool is judged alone.** A pool whose readings cannot be parsed
  refuses its own jobs and no other pool's. So does a pool with a line
  whose latest reading of its current window is over a day old
  (`LINE_STALE`). A pool with no reading of its current window (no
  reading at all, or only readings of a window that has ended) counts as
  unused and admits. That is right for a window that has just reset or
  has not begun (the Concierge's reading, 2026-11-29, row F1276, not
  russ's words). It also admits a pool whose meter stopped before its
  window reset, until the meter reads again: the day-old refusal holds a
  broken meter only up to its last reading's reset, and after that the
  provider's own limit is the only one.
- **A Claude login has its own pools.** A pool that names a `config_dir`
  is that login's alone, and a pool that names none is every login's. A
  job checked by its model is judged by the pools of the login it runs
  under (its `CLAUDE_CONFIG_DIR`, else `~/.claude`) and no other's, so
  russ's two subscriptions are two weeks with two lines (russ,
  2026-12-01, of spending from his second account: "Yes, proceed as
  planned."; row F1295). A check that names its pool (`--pool`) is
  judged by that pool alone. A coordinator's session file names its
  login (`config_dir`), and its turns and the runs they start use it.
  A model whose every pool is another login's has no answer and is
  refused.

A refusal by `check` for the line gives the pool's reading, its line and
when the line reaches the reading. A refusal made after the pools are
judged is followed by the pools that would admit a worker's job by quota
now (their concurrency and screens aside). When your pool is refused, send
the work to an open pool through the model chain's pick; do not wait for
the refused one.

A pool's concurrency limit and
[one screen at a time](/docs/rules/process/one-screen-per-unchained-pool.md)
still apply; they are not quota. The line's end, the allowance and the
length of a stale reading are the constants above `quota_refusal`.
A pool's `line_early_hours` in `~/.config/dcfs/pools.toml` (0 when it
names none) ends its line that many hours before its reset, so that the
pool is spent before its window ends although the pacing is inexact
(russ, 2026-12-01: "Let's do a line offset for all quota pools that
runs all quota pools out except max2 12h before its expiration. That
way there's some room for inaccuracy in our pacing."). A value that is
no number of hours from 0 to under the pool's window refuses that
pool's jobs only. Only a pool with a line has an end to move, and
"max2" is the second Claude week: both are the Concierge's reading,
not russ's words. The values russ asked for are set in his file, which
is outside the tree, so no check reads them.
A pool's `line_offset` in `~/.config/dcfs/pools.toml` moves its line by
that many points for every job, up or down, from the next check on. It is
russ's override: the design the Concierge put to russ on 2026-11-29 gave
him one number to edit, and he approved that design (row F1276); its text
is kept nowhere in the tree, so this is the Concierge's account of it,
and that no agent sets the number is the Concierge's reading, not russ's
words. No check enforces it yet. A PreToolUse refusal of an agent's Edit
or Write naming that file would enforce it for the file tools, though not
for a shell write.
A coordinator's turn costs its whole context on every tool call, and a
worker's step costs a small one, often on another pool: hands-on work
belongs to workers ([delegate down](/docs/rules/process/delegate-down.md)).
