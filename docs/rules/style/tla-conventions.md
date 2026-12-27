---
id: rule-tla-conventions
kind: local
mechanized: none
audience: [author, style-review, correctness, protocol]
strength: rule
section: 6
order: 10
layout: block
title: TLA+ conventions
index: protocol
index_order: 40
index_with: protocol-change-updates-model
---

When a commit changes a protocol step, the commit must change the model step of
the protocol step. When a model covers a fixed bug, the fixed bug must have a
`known_bugs/` variant. A changed model step must have a protocol event and a
`Trace.tla` action.

<!-- background -->

`formal/README.md` ("Changing the model", "Trace validation") has the
conventions; follow it. In short: a protocol change edits the step in
`formal/dcfs.tla` that stands for the code and keeps its comment naming the
dcfs function; a fixed bug the model can express gets a `known_bugs/`
variant whose test expects the counterexample; a changed step gets its
protocol event (`dcfs/protocol_events.h`) and `Trace.tla` action;
`tools/bazel test //formal/...` passes. Comments are boxed `(* ... *)` blocks
(`formal/dcfs.tla:1-20`).
