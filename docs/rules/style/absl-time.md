---
id: rule-absl-time
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 100
layout: bullet
title: Abseil time types
---

**Times are `absl::Time` and durations `absl::Duration` throughout** (russ,
2026-10-17). A time arriving in a C struct (`statx`, `timespec`) is
converted where it is pulled out of the struct. Provisional until 25.38
confirms the conversion is lossless.
