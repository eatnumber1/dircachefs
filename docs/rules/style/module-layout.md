---
id: rule-module-layout
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 170
layout: bullet
title: Module layout
index: style
index_order: 250
index_with: std-optional-string-view
index_label: module layout
---

A module must have a header, a source file and a test. The header comment of
a module must state the purpose of the module.

<!-- background -->

**A module** is `foo.h` + `foo.cc` + `foo_test.cc` and BUILD targets
`foo` and `foo_test`; header-only modules have a test only if they have
logic. Unpaired by design: `main.cc`, `errno.cc` (the errno table behind
`status.h`), `protocol_events_main.cc`. A module's header comment says
what it is for and which layering rule it obeys (`dcfs/backing.h`, from "The
backing layer").
