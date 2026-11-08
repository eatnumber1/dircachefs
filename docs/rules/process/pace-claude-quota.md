---
id: rule-pace-claude-quota
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: pace-claude-quota
order: 10
layout: bullet
title: Pace claude quota
index: process
index_order: 640
index_with: live-quota-readings
---

**The Claude plan is the scarce resource** (the orchestrator runs on it and
every coding agent does). Pace it so the week ends near 95%, never empty
before its reset. russ's own interactive use outside the project happens
throughout the week (russ, 2026-10-16: "save a little bit (maybe 5-10%?)
for unrelated interactive use", then "my interactive use will happen
throughout the week. That means as we get close to quota reset, you
should target getting closer to 100% (maybe 95%?)"). So the reserve for
him shrinks as the week runs out: the week's target is 95% at the reset,
and on each day the plan leaves (days left / 7) x 10% unspent for him, on
top of a reserve for red pushes that is released on the last day. Daily
budget = (95% - used - his reserve - red-push reserve) / days left.
**Thursday ramp (russ, 2026-10-18: "Since quotas reset on Friday, let's
ramp up spend on Thursday to try to get as close to 100% spent as possible
without going over. Don't worry about me doing out-of-band spend starting
on Thursday.")**, amended (2026-10-18, russ: "I don't actually think you can
effectively spend that slowly. Some of the items we have to do are big."):
the Monday to Wednesday daily targets (73.4, 76.8, 80.2) no longer apply.
The week overran (63% at 00:48 Sun, 83% at 12:50 Sun; the Sunday target was
70), so spend comes in lumps, one whole job at a time, each measured by a
live reading before and after it is dispatched: Mon, 17.2e's Opus re-review
and its fix round; Tue, 5.13's Sonnet review and merge; Wed, nothing new
(russ's use and red pushes only). The ceiling is about 91 at Wed end, then
the Thursday ramp to 97 and about 99 by the reset (Fri 01:00 PT). A Thursday
job starts only if its measured cost class fits what is left. From Thursday
on no reserve is kept for russ or for red pushes. Cause of the overrun: Opus
rounds on 22.5, 25.28b and 25.34 ran overnight with no pace check before
each dispatch.
russ, 2026-10-18 13:00 PT: 17.2e's Opus re-review runs now (started at 83%),
not Monday.
Measured cost class (2026-10-18, 17.2e round 3): an Opus re-review of a
mid-sized step: <1% of the weekly quota (83% before at 12:55, 83% after at
13:22). Use it to size the lumps above.
The orchestrator itself is the largest consumer: lean turns, hands-on work
delegated, Opus implementers only for protocol, identity, oracle and
security-relevant work, Sonnet for routine implementation, Haiku for
mechanical batches. Reviews are not paced down by path: they follow [one
quality bar](/docs/rules/process/one-quality-bar.md).
