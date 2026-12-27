---
id: rule-nodiscard
kind: local
mechanized: repo_shape:nodiscard_on_status
audience: [author, style-review]
strength: rule
section: 1.2
order: 200
layout: bullet
title: Where [[nodiscard]] goes
index: style
index_order: 230
index_with: std-optional-string-view
index_label: `[[nodiscard]]` (russ, 2026-10-10)
---

When a caller needs the returned value of a function, the function must carry
`[[nodiscard]]`. A `Status` function must not carry `[[nodiscard]]`.

<!-- background -->

**`[[nodiscard]]` goes on a function whose return type is not already
must-use, and never on one that returns `Status` or `StatusOr`** (russ,
2026-10-10, on `[[nodiscard]] absl::StatusOr<FsckArgs> ParseFsckArgs`:
"StatusOr already is marked [[nodiscard]], so putting it on the return
type of the method is redundant"). `absl::Status` and `StatusOr` carry
`ABSL_MUST_USE_RESULT` on the type, so every function returning them is
checked already; the attribute on such a function says nothing and is
removed (25.17: 38 sites). It stays, and is expected, where the type
itself is not must-use and dropping the value is a bug: an owned
`FileDescriptor` (a leak or a lost error), a report struct the caller
must act on (`CheckCacheDatabase`). Mechanically: `//tools/repo_shape`
refuses `[[nodiscard]]` (and `ABSL_MUST_USE_RESULT`) immediately before
`absl::Status` or `absl::StatusOr` in our C++ (25.17).
