---
id: rule-structural-style-checks
kind: local
mechanized: [//tools:style_checks_test, //tools:style_matchers_test, repo_shape:style_findings_last]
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

Fix a clang-tidy finding (//tools:style_checks_test) in the code; only where
impossible `NOLINT(check)` with a reason, never of a `custom-` matcher; add no
line to `tools/style_checks_allow.txt`.

<!-- background -->

**Structural style rules are checked by the pinned LLVM's own tools, in a
test of tier `small`** (25.21): `//tools:style_checks_test` runs
clang-tidy (`.clang-tidy`: the `google-`, `abseil-`, `bugprone-`, `cert-`,
`concurrency-`, `misc-`, `modernize-`, `performance-`, `portability-` and
`readability-` groups minus a deny-list in which every entry has a reason)
and the matchers (one file per rule in `tools/style_matchers/`, each
beginning with the style section it enforces, with a known-bad and a
known-good fixture that `//tools:style_matchers_test` checks), which
clang-tidy runs in the same pass as custom checks (`--experimental-custom-checks`,
the configuration generated from the files at build time: F4044), over `dcfs/`,
`bench/` and `tools/` with the build's own flags (`tools/style_checks.bzl`:
Bazel actions, cached per file). So `bazel test --config=fast //tools/...`
finds a violation in a diff with no one reading it. The findings that
existed when a check was switched on are in `tools/style_checks_allow.txt`,
keyed by file, function and check (never a line): a new finding fails, a
fixed one must be taken off the list, and the list only shrinks.
`pointer_without_nullability` is report-only (printed in the test log:
over 600 findings). Fix a finding in the code you touch; do not add
a line for new code. The order is: fix the code so that it satisfies the
check; where it cannot (the link-time fakes of `dcfs/testonly/` must have
external linkage), a `NOLINT`, `NOLINTNEXTLINE` or `NOLINTBEGIN` naming
the check in parentheses with the reason beside it, on the same line or in
the comment directly above (russ, 2026-10-17: it is an apology for
breaking the guide, and it stays at the site). A bare `NOLINT`, a wildcard
and a check name with no reason fail `//tools:style_checks_test`. The
allowlist is legacy backlog only: it shrinks and never gains a line. Every
BUILD file that declares C or C++ targets ends with `style_findings_here()`
(it reads only the targets above it); `repo_shape:style_findings_last` fails otherwise, and the packages with
no call are listed in `tools/repo_shape_style_uncovered.txt`, which only
shrinks. A package with the call is also read by the test and inside
`tools/style_checks.py`'s `OURS`, or listed in
`tools/repo_shape_style_unjudged.txt` with a followup row. The edit loop's scoped run of the same checks is
[`rule-quiet-output`](/docs/rules/process/quiet-output.md).
