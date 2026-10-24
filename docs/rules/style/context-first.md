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
---

**`Context &ctx` first** in every function that reads or writes the
cache database, mount table, fill guards or dirty set (`const Context &`
to only read, `cache::BeginFill`). Backing helpers that touch only a
descriptor take none (`backing::ReadFile(int fd, ...)`). Exception: the
protocol-event scopes take the recorder first (`protocol_events.h:381`).
