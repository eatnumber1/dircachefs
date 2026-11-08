---
id: rule-provider-terms-are-russs
kind: local
mechanized: none
audience: [author, orchestrator, rules, correctness, fact-check]
strength: rule
section: principle-settles-question
order: 20
layout: bullet
title: Provider terms are russ's to judge
index: process
index_order: 411
index_text: An agent neither researches nor rules on a provider's terms; it names the question and sends it to Main, who asks russ, and his judgment stands (russ, 2026-11-07, relayed by Main: "Whenever there is a question in the future of provider terms ask me and I will review them and judge.").
---

**An agent neither researches nor rules on a provider's terms** (russ,
2026-11-07, relayed by Main: "Whenever there is a question in the future of
provider terms ask me and I will review them and judge." and "Proceed on the
assumption that T is acceptable without wasting further tokens investigating
provider terms."; T, in Main's gloss: option T of the OpenCode-harness design
(Kleinrock's, not in the repository as of 2026-11-07), in which OpenCode
drives the agent loop and calls the unmodified `claude` and `agy` CLIs once
per turn, with their tools off, under russ's Claude subscription; the terms
in question were Anthropic's on subscription credentials, which russ read
himself and judged acceptable). (Main's reading, 2026-11-07:) whether a
provider's terms of service or usage policy allow a use of its models or its
quota is a question for russ, not a ruling any agent makes, provisional or
final: neither [principle settles
question](/docs/rules/process/principle-settles-question.md) nor the
provisional rulings of [questions and
rulings](/docs/rules/process/questions-and-rulings.md) reach it. The agent
that meets such a question names it (the provider, the use, and what depends
on the answer) and sends it to Main, who asks russ; it does not fetch or read
the terms to settle it. A judgment russ already gave on the same provider and
use settles the question (T is one); Main looks for one before asking, as for
any question, and russ's judgment stands until he changes it. Work that
depends on the answer waits for it, and other work goes on ([keep going when
away](/docs/rules/process/keep-going-when-away.md)).
