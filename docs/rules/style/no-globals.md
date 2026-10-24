---
id: rule-no-globals
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 1.8
order: 20
layout: bullet
title: No globals, singletons or thread_local
index: code
index_order: 140
index_with: context-first
---

**No globals, singletons or `thread_local`** (0 of each, but the backing
door's poisoned flag, `backing_door.cc`: russ, 2026-10-11, 1.6b). Shared
state lives in `Context` (`context.h:84`) or in an object the caller
owns.
