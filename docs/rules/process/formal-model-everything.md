---
id: rule-formal-model-everything
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: formal-model-everything
order: 10
layout: bullet
title: Model everything stateful or concurrent
index: protocol
index_order: 45
index_with: protocol-change-updates-model
---

A model in `formal/` must cover each stateful component. A component must not
land before the model of the component. A trace test must check each model
against the real code. `tools/repo_shape_models.txt` must list each stateful
component.

<!-- background -->

**Model everything that is stateful or concurrent** (russ, 2026-10-29): the
dcfs protocol, the lanes, the caches and the merge gate all go
into the formal model in `formal/`, in the same change as the code or in an
earlier model step of it. Every built model is cross-checked against the
traces the real code emits in a test (the `IdentTrace`
pattern; `formal/README.md`, "Trace validation"): a model is
covered by an existing trace spec only if it adds just properties or
constants over a traced base with no new or changed actions; a model that
adds or changes actions gets its own `*Trace.tla`.

**The registry** (russ, 2026-10-30, "Yes", on P7, "The models are the spec,
checked against the real code"): `tools/repo_shape_models.txt` lists each
stateful or concurrent component with the model and trace spec that cover it,
or a `gap:` line with the reason it has none. A component missing from it is
a gap nobody can see, a gap line for a component that now has both is
reported (the list only shrinks), and a registry of no component is no answer
([fail-no-answer](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/fail-no-answer.md)). A model written for
a component with a `gap:` line goes into its row in the same change, and the
`gap:` line comes off. A row says the model and trace files exist and fit (the
trace spec's `EXTENDS` line names the model), not that the code emits the
trace: the comment above a row names where the events come from.
`repo_shape:formal_model_registry` checks it, and every message names this
file and the component.
