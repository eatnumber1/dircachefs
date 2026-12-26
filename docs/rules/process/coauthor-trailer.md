---
id: rule-coauthor-trailer
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
purpose: A reader can tell which model wrote a commit.
who: [everyone]
applies_when: You write a commit message.
section: coauthor-trailer
order: 10
layout: bullet
title: Coauthor trailer
index: process
index_order: 570
index_text: The trailer names the model that wrote the commit (russ, 2026-10-18).
---

A commit must carry a `Co-Authored-By` line. The `Co-Authored-By` line must
name the model of the author.

<!-- background -->

**The trailer names the model that wrote the commit** (russ, 2026-10-18:
"Whichever model is the author should be listed as co-author.").
(Orchestrator's reading:) a brief says "include a Co-Authored-By trailer
naming your model in the final trailer block" (plus the session line), and
never pastes a fixed trailer.
The orchestrator's own commits carry its model (style 7).
