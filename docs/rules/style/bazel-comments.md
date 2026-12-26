---
id: rule-bazel-comments
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 3
order: 40
layout: bullet
title: Bazel comments
index: style
index_order: 1000
index_with: adl-hooks-hidden-friends
---

When the name of a Bazel target does not explain the Bazel target, the Bazel
target must carry a comment. An unusual flag, a `--wrap` option or a shared
list must carry a comment.

<!-- background -->

Comment a target when its name and attributes do not say why it exists
(about 64 of 149 targets have a comment). Always
comment a non-obvious flag (`copts = ["-O2"]`, `dcfs/BUILD.bazel:119-121`),
a `-Wl,--wrap`, and a list shared by several targets (`MAIN_DEPS`). An
obvious `cc_library` needs none; a comment names no plan step
([1.9](/docs/rules/style/no-step-numbers-in-comments.md)).
