---
id: rule-branching-not-error-handling
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.10
order: 30
layout: bullet
title: Branching is not error handling
slice: [errors]
index: code
index_order: 440
index_with: backing-syscalls-only-in-backing
---

`Status` returns with `RETURN_IF_ERROR` are the normal shape of error
handling and are not what this rule is about (section 1.6).
