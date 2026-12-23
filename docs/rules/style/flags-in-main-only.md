---
id: rule-flags-in-main-only
kind: local
mechanized: [//tools:style_checks_test, //tools:style_matchers_test, style_matcher:flags_outside_main, repo_shape:library_defines_main, //tools:repo_shape_test]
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

Define and read flags (`ABSL_FLAG`, `absl::GetFlag`) only in a program's main
file, and pass values down as parameters: a library, a header and a test
source have none.

<!-- background -->

**Flags are defined only in a program's main file** (TotW #103 "Flags Are
Globals"; russ, 2026-10-11, on `IsDcfsFlagFile` claiming every file
under `dcfs/`: "per https://abseil.io/tips/103 flags should only live in
main.cc anyway. So this is overly broad."). `ABSL_FLAG` appears in
`dcfs/main.cc` (and a tool's or bench's own main file), nowhere else;
code reads configuration through parameters and structs built in
`main`, never `absl::GetFlag` in a library. The usage-config predicate
that tells Abseil's `--help` which files hold flags names exactly the
main file, not a directory. Mechanically: the matcher
`tools/style_matchers/flags_outside_main.query` (run by
`//tools:style_checks_test`, with fixtures in `//tools:style_matchers_test`)
refuses a variable of type `absl::Flag<T>` (what `ABSL_FLAG` defines and
`ABSL_DECLARE_FLAG` declares), a use of one and a call of `absl::GetFlag`
or `absl::SetFlag`, unless it is written in the main file of a translation
unit, and that file defines a function named `main`. A flag in a library,
in a header, in a file whose `main` is in a header, or in a test's own
source (its main is gtest_main's) is refused; no allowlist (25.20). So
that a library cannot become a main file by gaining one, `repo_shape.py`
(`library_defines_main`, over the graph of `//tools:test_graph`) refuses a
`.cc` source of a `cc_library` that defines `main` and names a flag; a
library with a `main` and no flag is allowed by design (the runner of
generated tests, as `gtest_main` is).
