---
id: rule-markdown-style
kind: local
mechanized: none
audience: [author, style-review, fact-check]
strength: rule
section: 7
order: 40
layout: bullet
title: Markdown style
index: style
index_order: 670
index_with: prose-style
---

**Markdown follows Google's docguide**: ATX headings (`#`), one H1 per
file, `-` bullets, 80-column wrap (tables, links and code excepted), no
trailing whitespace, and fenced code blocks with the language declared
(`bash`, `text`, `c++`, `python`, `starlark`; `text` for output). The tree
already uses ATX only (0 setext), `-` only (0 `*`), no trailing
whitespace and no tabs in 24 docs outside `docs/plan/`; D1, D2 are the
rest.
