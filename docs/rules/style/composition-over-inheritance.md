---
id: rule-composition-over-inheritance
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 150
layout: bullet
title: Composition over inheritance
---

**Prefer composition over inheritance; inherit only from pure virtual
interfaces** (russ, 2026-10-18). A fake or decorator implements the
interface and holds what it wraps by reference, rather than deriving from
a concrete class.
