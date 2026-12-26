---
id: rule-bazel-style
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 3
order: 10
layout: bullet
title: Bazel style
index: style
index_order: 540
index_text: Bazel files follow buildifier's BUILD style; everything goes through Bazel; third-party code is fetched and pinned by Bazel (test-only code may be checked in, still pinned: [test-only code](/docs/rules/licenses/test-only-code.md)).
---

A BUILD file must follow the style of buildifier. A line of a BUILD file must
not exceed 80 columns.

<!-- background -->

Bazel's BUILD style guide, as buildifier enforces it (1.1). BUILD, .bzl and
.bazelrc lines are wrapped at 80 columns (repo_shape long_lines; buildifier
does not wrap them).
