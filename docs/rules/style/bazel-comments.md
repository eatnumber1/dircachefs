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
---

Comment a target when its name and attributes do not say why it exists
(about 64 of 149 targets have a comment). Always
comment a non-obvious flag (`copts = ["-O2"]`, `dcfs/BUILD.bazel:119-121`),
a `-Wl,--wrap`, and a list shared by several targets (`MAIN_DEPS`). An
obvious `cc_library` needs none; a comment names no plan step
([1.9](/docs/rules/style/no-step-numbers-in-comments.md)).
