---
id: rule-status-only-error-channel
kind: local
mechanized: repo_shape:errno_outside_wrappers
audience: [author, style-review]
strength: rule
section: 1.6
order: 30
layout: block
title: Status is the only error channel
index: style
index_order: 350
index_with: error-handling-one-page
---

A function must return an error as an `absl::Status` or a `StatusOr`. Code must
not use `errno` outside a syscall wrapper.

<!-- background -->

**`absl::Status`/`StatusOr<T>` are the only error channel**: no error
codes, no `errno` outside the syscall wrappers. `std::optional<T>` means
"absent is normal"; `StatusOr<std::optional<T>>` when it can also fail.

A function returning an owned descriptor carries `[[nodiscard]]`; one
returning `Status` or `StatusOr` does not, the type already is (1.2).
