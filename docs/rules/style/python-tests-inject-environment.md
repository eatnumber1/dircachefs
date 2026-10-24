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
---

**Tests inject the environment and the clock as parameters**
(orchestrator's ruling, 2026-10-16): `def f(environ=os.environ)`, a
`now` argument; `mock.patch` only for what cannot be injected (the
injection rule of AGENTS.md).
