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

**Model everything that is stateful or concurrent** (russ, 2026-10-29): the
dcfs protocol, the lanes, the caches, the foreman and the merge gate all go
into the formal model in `formal/`, in the same change as the code or in an
earlier model step of it. Every built model is cross-checked against the
traces the real code emits in a test (the `GateTrace`, `MergeTrace` and
`IdentTrace` pattern; `formal/README.md`, "Trace validation"): a model is
covered by an existing trace spec only if it adds just properties or
constants over a traced base with no new or changed actions; a model that
adds or changes actions gets its own `*Trace.tla`.
