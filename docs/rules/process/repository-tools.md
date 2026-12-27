---
id: rule-repository-tools
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
purpose: A private script used in place of the reviewed merge tool lost half of a change.
who: [everyone]
applies_when: You need a script that changes the repository, or want to change tools/agents.
section: repository-tools
order: 10
layout: block
title: Repository tools
index: process
index_order: 760
index_text: A tool that changes the repository or main lives in tools/ and is reviewed; scratch scripts only read (russ, 2026-10-24: "I've been noticing this issue where we have a policy you're not following repeatedly. What can we do about it?").
---

- A scratch script must not change the repository.
- When no reviewed tool fits, an agent must file a follow-up.
- An agent must not write a parallel tool.

<!-- background -->

A tool that changes the repository or `main` lives in `tools/` and is
reviewed; a scratch script only reads. When a reviewed tool does not fit,
file a follow-up and ask, never build a parallel one. The incident that set
this: the orchestrator submitted steps all day with a private squash script,
`land2.sh` in its job scratch, instead of the reviewed merge tool, and
lost 25.162's code half. Enforcement of the merge path is 25.173's hook
(F139) (russ, 2026-10-24: "I've been noticing this issue where we have a
policy you're not following repeatedly. What can we do about it?").

**Don't keep adding to the tooling.** russ, 2026-12-11, refusing a queue
priority for landings: "No, leave it. We did a process reset because of
decisions like this. We kept adding to the tooling." `tools/agents` was
frozen from then until 2026-12-23 ("I think we can unfreeze tools/agents
now"): it changes like any other code, with a test and one review
(`AGENTS.md`, "How we stay fast").
