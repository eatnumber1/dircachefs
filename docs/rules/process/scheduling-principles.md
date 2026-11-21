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
index_text: Work has priority classes, and every scarce resource goes to the highest first (russ, 2026-11-20: "Priority classes: yes"); the class belongs to the work item, and a change's path to landing, fix rounds and the other-family second review included, has the landing class (russ, 2026-11-20: "A change's path to landing includes fix rounds if it needs fix rounds"; "Yes, apply now"); no pacing knob (russ, 2026-11-20: "I don't need a knob like this"); Main's principles, row F1190.
---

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
   launcher or the role. Whoever launches a job for an item, the job has
   the item's class.
3. **A change's path to landing has the landing class**: its review
   rounds, every reviewer on it (deciding and other-family alike), its
   gate runs and its land, and its fix rounds when it needs them (russ: "A
   change's path to landing includes fix rounds if it needs fix rounds.
   Otherwise it's not a 'path to landing'."). The other-family second
   review has it now, not only once row F1100 lands (russ, choosing that
   option: "Yes, apply now").
4. **Work conservation.** A resource never sits idle or expires unspent
   while admissible work waits (russ, 2026-11-20: "Holding Erlang while
   quota expires unspent is a waste"; [spend perishable
   quota](/docs/rules/process/spend-perishable-quota.md)).
5. **Scarcity picks the pool.** Among pools whose models are screened for
   the role, the one whose capacity expires soonest unused comes first;
   Max last when another fits.
6. **Quota never lowers the bar**: scarcity delays work, never skips a
   required review or check ([one quality
   bar](/docs/rules/process/one-quality-bar.md)).
7. **Events, not timers**: a waiting job is reconsidered when something
   changes ([no timers](/docs/rules/style/no-timers.md)).
8. **Ceilings and money gates are hard limits** that no class overrides.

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
Fagan's work on claims makes the class follow the work item, as 2 asks
(Main 826). Until they enforce 2 and 3, the rule is mechanized: none.
