---
id: rule-rules-homed-once
kind: local
mechanized: none
audience: [author, rules]
strength: rule
section: rules-homed-once
order: 10
layout: block
title: Rules homed once
index: process
index_order: 380
index_with: rule-index
---

A rule is homed once. `.claude/agents/*.md` name the indexes each role always
reads and restate no rule; they, `.claude/skills/**/*.md` and `CLAUDE.md` carry
no "russ, 20NN-" attribution beyond the role-only ones counted in
`tools/repo_shape_attributions.txt`: move the rule to its home as a rule file
and point to it.
