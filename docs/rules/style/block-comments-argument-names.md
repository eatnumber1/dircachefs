---
id: rule-block-comments-argument-names
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.9
order: 100
layout: bullet
title: /* */ only for argument names
index: style
index_order: 980
index_with: adl-hooks-hidden-friends
---

Code may use a block comment only for an argument name. A C file may use a
block comment.

<!-- background -->

`/* */` only for argument names (`/*is_dir=*/false`) and in `tools/*.c`.
