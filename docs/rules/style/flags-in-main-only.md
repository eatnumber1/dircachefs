---
id: rule-flags-in-main-only
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 70
layout: bullet
title: Flags are defined only in main
index: style
index_order: 170
index_with: std-optional-string-view
index_label: flags only in main (russ, 2026-10-11)
---

**Flags are defined only in a program's main file** (TotW #103 "Flags Are
Globals"; russ, 2026-10-11, on `IsDcfsFlagFile` claiming every file
under `dcfs/`: "per https://abseil.io/tips/103 flags should only live in
main.cc anyway. So this is overly broad."). `ABSL_FLAG` appears in
`dcfs/main.cc` (and a tool's or bench's own main file), nowhere else;
code reads configuration through parameters and structs built in
`main`, never `absl::GetFlag` in a library. The usage-config predicate
that tells Abseil's `--help` which files hold flags names exactly the
main file, not a directory. Mechanically: `repo_shape.py` refuses
`ABSL_FLAG(` and `absl::GetFlag(` outside files named `main.cc` (or the
binary's own `<name>.cc`), no allowlist (25.20).
