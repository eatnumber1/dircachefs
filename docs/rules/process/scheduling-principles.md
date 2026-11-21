---
id: rule-scheduling-principles
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: scheduling-principles
order: 10
layout: block
title: Scheduling principles
index: process
index_order: 638
index_text: On russ's goals of 2026-11-14, P1 (no quota expires unused while fit work was queued) and P2 (scarce spend follows russ's work order, priority passing backward through prerequisites; row F941): work has priority classes, and every scarce resource goes to the highest first (russ, 2026-11-20: "Priority classes: yes"); the class belongs to the work item, and a change's path to landing, fix rounds and the other-family second review included, has the landing class (russ, 2026-11-20: "A change's path to landing includes fix rounds if it needs fix rounds"; "Yes, apply now"); no pacing knob (russ, 2026-11-20: "I don't need a knob like this"); the pool's physical limit and the money gates are hard limits, the planning target not (russ, 2026-11-08: "We have to live within it."; row F998); Main's principles, row F1190.
---

The base is russ's goals of 2026-11-14, as row F941 records them (relayed
in Main 370): "P1 no quota expires unused while fit work was queued, across
pool dependencies and every window length including zero; a pool that will
not be fully spent admits fit work regardless of priority. P2 where quota
is scarce, spend follows russ's work order and priority passes backward
through prerequisites, including coordinator turns unlocking expiring
worker quota". Main's rulings of 2026-11-14 (Main 361 to 379, in row
F941) stand with them: no reserved share, aging or chosen wait constants,
and a reserve only where it emerges from a dependency. The numbered
principles below serve P1 and P2.

russ, 2026-11-20, asking for them: "Help me develop a cogent design for
pacing. What's our goals here? Something like 'work has priorities, and
important work gets quota and Bazel time before less important'. ... I
think that once we write down these principles, these incoherent decisions
we've been making go away." Main proposed eight principles and three
questions; russ answered: "1. Priority classes: yes", "2. We can delete
pacing if it's unnecessary by the deletion date. I don't need a knob like
this." and "3. A change's path to landing includes fix rounds if it needs
fix rounds. Otherwise it's not a 'path to landing'." The principles are
Main's words, 2026-11-20 (Main 826), with russ's answers applied; russ's
words are quoted where they are his.

1. **Priority.** More important work gets every scarce resource first
   (quota pools, Bazel gate slots, lanes, review seats), in one order. The
   classes, highest first (russ: "Priority classes: yes"): an outage;
   landing work; the work russ has ranked; screens and studies; the rest.
2. **Priority belongs to the work item** (its row or change), not to the
   launcher or the role, and passes backward through prerequisites (P2).
   Whoever launches a job for an item, the job has the item's class. Row
   F948 builds this.
3. **A change's path to landing has the landing class**: its review
   rounds, every reviewer on it (deciding and other-family alike), its
   gate runs and its land, and its fix rounds when it needs them (russ: "A
   change's path to landing includes fix rounds if it needs fix rounds.
   Otherwise it's not a 'path to landing'."). The other-family second
   review has it now, not only once row F1100 lands (russ, choosing that
   option: "Yes, apply now").
4. **Work conservation.** A resource never sits idle or expires unspent
   while admissible work waits. This is P1: free and paid pools are one
   kind, with the window a parameter down to zero (russ, 2026-11-20:
   "Holding Erlang while quota expires unspent is a waste"; [spend
   perishable quota](/docs/rules/process/spend-perishable-quota.md)).
5. **Scarcity picks the pool.** Among pools whose models are screened for
   the role, the one whose capacity expires soonest unused comes first;
   Max last when another fits.
6. **Quota never lowers the bar**: scarcity delays work, never skips a
   required review or check ([one quality
   bar](/docs/rules/process/one-quality-bar.md)).
7. **Events, not timers**: a waiting job is reconsidered when something
   changes ([no timers](/docs/rules/style/no-timers.md)).
8. **The pool's physical limit and the money gates are hard limits** no
   class overrides (russ, 2026-11-08, on a DeepSeek top-up, relayed in
   Main 827: "No top-up. Our subscriptions provide plenty of quota over
   time. We have to live within it."). The planning target is not one of
   them: the outage class passes the target up to the pool's own limit
   (row F998), and the landing class passes the pace line only (Main
   828).

**Pacing has no availability knob** (russ: "I don't need a knob like
this"). The pace line stays as
[pace week pools](/docs/rules/process/pace-week-pools-until-planning.md)
has it until its deletion date, and is deleted then if it is unnecessary
(russ: "We can delete pacing if it's unnecessary by the deletion date").
The aim of 1 to 8 is that it is unnecessary by then.

Why (Main, 2026-11-20): one order for every resource replaces decisions
made case by case: the split between deciding and second reviews in
pacing, claims typed on every launch, `--deciding-review` as a pacing
exemption, outages opened only to escape pacing waste, a hand-ordered
"lands first", and hand routing to underused pools.

Row F1100 (Erlang) puts 1 to 3 into admission's model and then its code;
row F948 makes the class follow the work item, as 2 asks. Until they
enforce 2 and 3, the rule is mechanized: none.
