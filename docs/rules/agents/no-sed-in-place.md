---
id: rule-no-sed-in-place
kind: local
mechanized: //tools/agents:bash_guard_test
audience: [author]
strength: rule
purpose: The permission check refuses the whole command without saying why.
who: [everyone]
applies_when: You are about to edit a file from a shell command.
section: no-pkill-self
order: 30
layout: bullet
title: No sed in place
index: process
index_order: 335
index_text: Never `sed -i` or `--in-place`: edit with the Edit tool; bash_guard refuses it.
---

An agent must not run `sed -i`.

<!-- background -->

`sed` has no allow rule (russ, 2026-12-20, F1645), so the permission check
refuses the whole command without a reason or asks him;
`tools/agents/bash_guard.cc` refuses it first and says why.
