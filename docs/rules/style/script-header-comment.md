---
id: rule-script-header-comment
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 4
order: 80
layout: bullet
title: A script's header comment
index: style
index_order: 1040
index_with: adl-hooks-hidden-friends
---

A comment right after the shebang says what the script does and how it
runs (63 of 63 scripts). Check names are lower case with hyphens. The zsh
caveats belong in `docs/plan/process.md` ('zsh with noclobber'), not
scripts.
