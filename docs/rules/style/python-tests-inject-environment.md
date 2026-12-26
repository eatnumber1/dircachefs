---
id: rule-python-tests-inject-environment
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 5
order: 40
layout: bullet
title: Python tests inject the environment
index: style
index_order: 870
index_text: Python, split out of a larger rule:
index_note: (orchestrator ruling, 2026-10-16)
---

A Python function must take the environment and the clock as a parameter. A
Python test must not patch an injectable dependency.

<!-- background -->

**Tests inject the environment and the clock as parameters**
(orchestrator's ruling, 2026-10-16): `def f(environ=os.environ)`, a
`now` argument; `mock.patch` only for what cannot be injected (the
injection rule of AGENTS.md).
