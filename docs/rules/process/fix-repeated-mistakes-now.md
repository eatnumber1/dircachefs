---
id: rule-fix-repeated-mistakes-now
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: fix-repeated-mistakes-now
order: 10
layout: bullet
title: Fix a repeated mistake now
index: process
index_order: 412
index_text: The guard against a mistake an agent keeps repeating (a checklist, a hook, a check) is started now, not queued behind other work (russ, 2026-10-25).
---

**The guard against a mistake you keep repeating is started now, not queued
behind other work** (russ, 2026-10-25, when Main filed the orchestrator's
checklists as one high-priority step: "No, not H priority. You keep repeating
the same mistake. Mistakes are fine, repeating the same mistake is not. Let's
do the checklists now using a foreman."). The guard (a checklist, a hook, a
check) is cheap, and every repeat while it waits costs more.
