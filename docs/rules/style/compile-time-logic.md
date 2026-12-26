---
id: rule-compile-time-logic
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.1
order: 110
layout: bullet
title: Move logic to compile time
index: code
index_order: 350
index_with: mechanize-rules
---

Code should decide at compile time instead of run time. When a call site
knows an operation selector, the operation selector must be a template
argument.

<!-- background -->

**Move logic to compile time where you can** (russ, 2026-10-17): the
type system, `constexpr`, `consteval`. An operation selector known at the
call site (fcntl's `cmd`, an ioctl request) is a template argument; a
runtime overload exists only where the value must come from a variable.
