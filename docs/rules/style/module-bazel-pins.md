---
id: rule-module-bazel-pins
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 3
order: 90
layout: bullet
title: MODULE.bazel pins
index: style
index_order: 1020
index_with: adl-hooks-hidden-friends
---

A pin must carry a comment on the purpose of the pin. A build must not
rewrite `MODULE.bazel.lock`.

<!-- background -->

`MODULE.bazel`: a comment above a pin says what it is for and where its
README is (7 of 13 `http_archive`s, 4 of 14 `bazel_dep`s; the others are
self-evident). `MODULE.bazel.lock` is never rewritten silently
(`--lockfile_mode=error`). `.bazelrc` flags carry the reason.
