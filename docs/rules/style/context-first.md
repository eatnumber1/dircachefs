---
id: rule-context-first
kind: local
mechanized: style_matcher:context_not_first
audience: [author, style-review, correctness]
strength: rule
section: 1.8
order: 10
layout: bullet
title: Context first
index: code
index_order: 130
index_text: `Context &ctx` first, no globals or `thread_local`, no database transaction across a backing syscall.
---

The first parameter of a cache function must be the `Context`. The first
parameter of a protocol-event scope must be the recorder.

<!-- background -->

**`Context &ctx` first** in every function that reads or writes the
cache database, mount table, fill guards or dirty set (`const Context &`
to only read, `BeginFill`). Backing helpers that touch only a
descriptor take none (`ReadFile(int fd, ...)`). Exception: the
protocol-event scopes take the recorder first (`protocol_events.h:381`).
