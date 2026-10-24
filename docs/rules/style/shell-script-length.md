---
id: rule-shell-script-length
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 4
order: 60
layout: bullet
title: Shell script length
index: style
index_order: 840
index_with: google-shell-applies
index_note: (russ, 2026-10-07)
---

**Length.** The guide says a script over 100 lines should be rewritten in a
structured language. 37 scripts are over 100 lines (27 guest, 10 host;
the guest scripts total 8,418 lines). russ accepted shell for guest tests
(2026-10-07): they stay, with shared helpers in `lib.sh` instead of
copies (C15). New host-side tooling over 100 lines is Python (section 5).
