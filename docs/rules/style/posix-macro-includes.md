---
id: rule-posix-macro-includes
kind: local
mechanized: //tools:style_checks_test
audience: [author, style-review]
strength: rule
section: 1.1
order: 60
layout: bullet
title: A POSIX macro comes from its C header
index: style
index_order: 760
index_with: pointer-nullability
index_note: (orchestrator ruling, 2026-10-18)
---

Include a POSIX macro (`WIFEXITED`, `SIGKILL`, `SEEK_SET`) from the C header
include-cleaner names, with `NOLINTNEXTLINE(modernize-deprecated-headers)` and
the reason in the comment above.

<!-- background -->

**A POSIX macro that include-cleaner attributes to a C header is included
from that header.** A macro such as `WIFEXITED`, `SIGKILL` or `SEEK_SET`
gets `NOLINTNEXTLINE(modernize-deprecated-headers)` on its include, with the
reason in the comment directly above it (orchestrator ruling, 2026-10-18).
