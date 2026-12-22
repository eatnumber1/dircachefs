# F199: what stricter rules should give us, 2026-12-22

Written by: Claude Opus 5.5 (Dircachefs Mechanization), from a conversation
with russ. His intent, 2026-12-22: "I'm trying to lift rules into a more
strongly typed, machine checkable, verifiable type of 'code' for AIs to read."
Asked for goals first, he agreed with the seven below ("Yes I agree with these
goals."). The order is the writer's; russ did not rank them. The column "How
we would know" is the writer's too, and he has not seen it.

| | Goal | How we would know |
|---|---|---|
| 1 | **russ's intent survives.** A reader months later, without the conversation, understands what he meant | a fresh reader, given only the rule, states its purpose, and it matches his words |
| 2 | **Every reader takes the same meaning.** Different models and sessions decide the same way in the same situation | several readers answer the same cases, and we count the disagreements |
| 3 | **Mistakes in a rule surface when it is written**, not when an agent acts on it: conflicts, undefined terms, references to things that are gone, cases nobody covered | plant such mistakes and count how many the build refuses |
| 4 | **An agent sees the rules that apply to what it is doing**, and only those | for a set of tasks: how many needed rules it was shown, and how many words it had to read |
| 5 | **We know whether each rule works**: enforced by a build, judged by a reviewer, or only hoped for, and whether a violation is found | every rule states which, and an enforced one has a violation its check was seen to refuse |
| 6 | **Rules are safe to change.** A ruling changes in one place, and what relied on the old one is found and updated | replace a ruling, and the build names every rule that rested on it |
| 7 | **Judgement shrinks over time.** What a machine can decide moves to a machine; the rest is marked as judgement | the count of rules in each state, over time |

Not goals: strictness for its own sake, removing all judgement, more process.

Goals 1 and 3 pull against each other: a strict format records what to do well
and why badly. So a rule states its purpose, in russ's words where we have
them, whatever else its format says.

## What went wrong on the day these were written

| What happened | Goal |
|---|---|
| F501 kept five rules' names and not their meaning; one was then misread | 1 |
| `load-agnostic-tests.md` said CPU budgets are sometimes held; none exists (F834) | 3 |
| Rule files wait for rows that were closed without the work (F4031) | 3, 6 |
| `docs/rules` is about 148,000 words, more than anyone keeps in mind | 4 |
| An inventory said checks enforce 42 rules marked `none`; read closely, 25 are only partly enforced | 5 |

Most of these are missing or broken links between a rule and something else
(its purpose, its check, the row it waits for), not unclear grammar. That
agrees with the parser trial (`english-parser-trial-2026-12-22.md`).
