---
id: rule-rule-index
kind: local
mechanized: [repo_shape:rule_index, repo_shape:rule_indexes_stale]
audience: [author]
strength: rule
section: rule-index
order: 10
layout: block
title: Rule index
index: process
index_order: 370
index_text: Every ratified rule has one line in one topic index, with russ's words, the date and a link to its reasoning (russ, 2026-10-18: "make AGENTS.md the complete index"); a rule is homed once, and agent files restate none.
---

Every ratified rule has one line, with russ's words, the date and a link to its
reasoning, in one of the topic indexes under `docs/rules/` (russ, 2026-10-18:
"make AGENTS.md the complete index", then "multiple 'roles'": AGENTS.md says
which index to read in which case). This file holds only what every task needs.
A rule is one file, `docs/rules/<topic>/NAME.md`, with its text, its reasoning
and front matter (`tools/rules_gen.py` lists the keys, among them the line the
rule has in its topic index). The documents that carried rules (`AGENTS.md`,
`docs/style.md`, `docs/design.md`, `docs/licenses.md`, `docs/plan/process.md`
and `docs/plan/orchestrator.md`) are generated from the template
`docs/rules/<topic>/_sections.md`, with each rule in its place, and the topic
indexes from the templates `docs/rules/_index-<name>.md` and the front matter;
`bazel run //tools:rules_gen -- --write` writes them. `tools/repo_shape.py`
fails on a rule left in a document as a marker `<a id="rule-NAME"></a>`, a link
to a rule by anchor, a rule file without front matter, a `mechanized:` naming no
real check, a rule in no index and a generated file that is stale.
