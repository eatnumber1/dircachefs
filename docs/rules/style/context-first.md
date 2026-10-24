---
id: rule-context-first
kind: local
mechanized: none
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

**`Context &ctx` first** in every function that reads or writes the
cache database, mount table, fill guards or dirty set (`const Context &`
to only read, `cache::BeginFill`). Backing helpers that touch only a
descriptor take none (`backing::ReadFile(int fd, ...)`). Exception: the
protocol-event scopes take the recorder first (`protocol_events.h:381`).
