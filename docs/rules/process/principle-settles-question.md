---
id: rule-principle-settles-question
kind: local
mechanized: none
audience: [orchestrator, rules]
strength: rule
section: principle-settles-question
order: 10
layout: bullet
title: Principle settles question
index: process
index_order: 410
index_with: questions-and-rulings
---

**When a ratified principle settles a question, rule; do not ask** (russ,
2026-10-17, on Q-19 (atomic `O_TRUNC`), which "behave like the backing"
settles: "Yeah! Why isn't this obvious and therefore something you
automatically answer?"). (Orchestrator's reading:) before putting a question
to russ, check the plan, `docs/design.md`'s principles, the style rulings and
the earlier rulings. If they settle it, rule, record it with the principle
cited, and report it as decided. A recorded code comment giving a convenience
reason is not a reason to ask. Ask only when principles conflict, none applies
or the cost is out of proportion, and say which. A question no principle or
ruling settles is asked freely, except that one whose answer can be derived or
measured (a threshold, a cost) goes first to the foreman whose subject it is
(`docs/plan/efforts/README.md`), and russ gets what derivation and measurement
leave open (Main's reading, 2026-11-06, after russ, on a threshold Main had
put to him: "I want our statistician (Hoare?) to figure out the right answer
and not just ask us to make something up."; `docs/philosophy.md`: "When a
trade-off is unknown, measure it instead of guessing"). Asking needs no formal
gate and no list to go through first (russ, 2026-10-27, declining questions
generated from the follow-up rows: "I'm concerned you'll follow it too
strictly. You should feel free to ask me questions without beauraucracy.");
a question left unanswered is recorded afterwards, as [every question to
russ has a row](/docs/rules/process/russ-questions-ledger.md) says. Before
asking, the check is a quick
look at the row, `docs/plan/log.md` or the transcript for a ruling russ
already gave (that day Main had asked whether to run a review russ approved
the day before: "you asked me if you should do something I already told you to
do"). The same look comes before offering russ an option, for a ruling that
excludes it (russ, 2026-10-28, on an option a row ruled out: "No. Hermeticity
is a firm rule.").
