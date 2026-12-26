---
id: rule-signature-says-can-fail
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.6a
order: 60
layout: bullet
title: The signature says whether a call can fail
index: style
index_order: 410
index_with: function-shape
---

The wrapper of a fallible syscall must return an `absl::Status` or a
`StatusOr`. The wrapper of an infallible syscall must not return an
`absl::Status`.

<!-- background -->

**The signature says whether a call can fail; nothing else needs to**
(russ, 2026-10-10: "If the syscall can fail it returns a Status, and
Status cannot be silently ignored (it has `[[nodiscard]]`)"). A
`syscalls::` wrapper for a call that can fail returns `absl::Status` or
`StatusOr`, which the compiler refuses to drop; one for a call that
cannot fail returns its value or nothing (`syscalls::setfsuid` returns
the previous uid, `syscalls.h:34`). So a bare call is correct by
construction and needs no comment, no result check, no read-back and no
branch (1.10a). The one thing to get right is the wrapper's signature
(section 1.5): a syscall that can fail must not be wrapped as if it
could not.
