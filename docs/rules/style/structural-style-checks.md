---
id: rule-structural-style-checks
kind: local
mechanized: [//tools:style_checks_test, //tools:style_matchers_test]
audience: [author, style-review]
strength: rule
section: 1.1
order: 30
layout: bullet
title: Structural style rules are checked by LLVM
index: style
index_order: 50
index_with: formatting-enforced
---

**Structural style rules are checked by the pinned LLVM's own tools, in a
test of tier `small`** (25.21): `//tools:style_checks_test` runs
clang-tidy (`.clang-tidy`: the `google-`, `abseil-`, `bugprone-`, `cert-`,
`concurrency-`, `misc-`, `modernize-`, `performance-`, `portability-` and
`readability-` groups minus a deny-list in which every entry has a reason)
and clang-query (one file per rule in `tools/style_matchers/`, each
beginning with the style section it enforces, with a known-bad and a
known-good fixture that `//tools:style_matchers_test` checks) over `dcfs/`,
`bench/` and `tools/` with the build's own flags (`tools/style_checks.bzl`:
Bazel actions, cached per file). So `bazel test --config=fast //tools/...`
finds a violation in a diff with no one reading it. The findings that
existed when a check was switched on are in `tools/style_checks_allow.txt`,
keyed by file, function and check (never a line): a new finding fails, a
fixed one must be taken off the list, and the list only shrinks.
`status_uninitialized` and `pointer_without_nullability` are report-only
(printed in the test log). Fix a finding in the code you touch; do not add
a line for new code. The order is: fix the code so that it satisfies the
check; where it cannot (the link-time fakes of `dcfs/testonly/` must have
external linkage), a `NOLINT`, `NOLINTNEXTLINE` or `NOLINTBEGIN` naming
the check in parentheses with the reason beside it, on the same line or in
the comment directly above (russ, 2026-10-17: it is an apology for
breaking the guide, and it stays at the site). A bare `NOLINT`, a wildcard
and a check name with no reason fail `//tools:style_checks_test`. The
allowlist is legacy backlog only: it shrinks and never gains a line. The edit
loop's scoped run of the same checks is
[`rule-quiet-output`](/docs/rules/process/quiet-output.md).
