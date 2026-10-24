---
id: rule-root-required
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: root-required
order: 10
layout: bullet
title: Root required
index: code
index_order: 50
index_text: Root is required; there are no unprivileged fallbacks.
---

**Root.** dcfs needs `CAP_DAC_READ_SEARCH` for `open_by_handle_at`,
`CAP_SYS_ADMIN` to mount and to register passthrough backing files, and
`CAP_SETUID`/`CAP_SETGID` to take on callers' filesystem credentials.
There are no fallback paths for running without them (for example, no
name-based walk when `open_by_handle_at` fails with `EPERM`).
