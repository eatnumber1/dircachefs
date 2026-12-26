---
id: rule-guest-script-shfmt-conversion
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 4
order: 90
layout: bullet
title: Converting a guest script to shfmt
index: style
index_order: 860
index_with: google-shell-applies
index_note: (orchestrator ruling, 2026-10-18)
---

Before an author adds a line to a guest script, the author must format the
guest script with `shfmt -i 2`.

<!-- background -->

**A guest script converts to `shfmt -i 2` in its own style** (orchestrator
ruling, 2026-10-18): the conversion is committed before new lines are added
to the script, and no new line is tab-indented. The conversion is a
mechanical reformat (1.1): its commit uses the `style:` prefix and is listed
in `.git-blame-ignore-revs`.
