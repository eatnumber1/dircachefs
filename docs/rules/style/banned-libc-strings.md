---
id: rule-banned-libc-strings
kind: local
mechanized: style_matcher:banned_libc
audience: [author, style-review]
strength: rule
section: 1.2
order: 91
layout: bullet
title: Banned libc string functions
index: style
index_order: 741
index_with: pointer-nullability
index_note: (russ, 2026-10-24)
---

No `atoi`, `strto*`, `sscanf`, `strcpy`, `strcat` or `strtok`, nor their kin;
the finding names each Abseil replacement.

<!-- background -->

**Banned: the libc string functions Abseil has a substitute for** (russ,
2026-10-24: "let's ban sprintf and snprintf in our codebase. Same goes for
fprintf, printf, etc. all the functions that Abseil provides substitutes for.
That should have gotten caught mechanically."). Tests included, with no
allowlist: the tree had no use when the check was made (2026-12-26). The
printf family is the rule on program output's. Why: `atoi` answers 0 for a text
that is no number, `strtol` says so only to a caller who asks its end pointer
and errno, and `strcpy` and `strtok` write through a bare pointer; see
https://abseil.io/docs/cpp/guides/strings.

`tools/style_matchers/banned_libc.query` reports every use of the names, an
address taken included. It reads C++ only: no `.c` file is analysed (F1574).
