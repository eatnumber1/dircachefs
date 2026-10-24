---
id: rule-zsh-noclobber
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: zsh-noclobber
order: 10
layout: bullet
title: Zsh noclobber
index: process
index_order: 340
index_text: zsh has `noclobber`: overwrite with `>|`; `make` and `diff` are broken functions.
---

zsh with `noclobber`: overwrite files with `>|`. `make` and `diff` are
broken shell functions on the command line: use `command make`,
`command diff` (scripts with a shebang are unaffected).
