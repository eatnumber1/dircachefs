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
index: style
index_order: 220
index_with: std-optional-string-view
index_label: composition over inheritance (russ, 2026-10-18)
---

A class may inherit only from a pure virtual interface. A fake must hold the
wrapped object by reference.

<!-- background -->

**Prefer composition over inheritance; inherit only from pure virtual
interfaces** (russ, 2026-10-18). A fake or decorator implements the
interface and holds what it wraps by reference, rather than deriving from
a concrete class.
