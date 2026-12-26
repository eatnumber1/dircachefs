---
id: rule-names-are-bytes
kind: local
mechanized: none
audience: [author, style-review, correctness, protocol]
strength: rule
section: 1.8
order: 90
layout: bullet
title: Names are bytes
index: code
index_order: 90
index_text: File names are bytes; escape them whenever printed (from phase 9).
---

Code must treat a file name as bytes. Code must escape each printed file
name.

<!-- background -->

**Names are bytes**: `std::string`/`string_view`, `char *` only at the
syscall, SQLite and libfuse boundaries (1.2, "No `char *` for strings"),
`EscapeBytes` when printed, `memcmp` order.
