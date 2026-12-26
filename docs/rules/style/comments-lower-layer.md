---
id: rule-comments-lower-layer
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.9
order: 50
layout: bullet
title: A lower layer's comment is for any caller
index: style
index_order: 480
index_with: comments-self-explanatory
---

The comment of a function must describe the function for each caller. The
comment of a call must state the reason for the call.

<!-- background -->

**A comment in a lower layer says what its function does for any caller.**
Why a particular caller calls it is written at that caller (russ,
2026-10-17: "You stated exactly the reason why.").
