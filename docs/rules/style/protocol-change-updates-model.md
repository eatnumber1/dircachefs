---
id: rule-protocol-change-updates-model
kind: local
mechanized: none
audience: [author, style-review, correctness, protocol]
strength: rule
section: 1.8
order: 80
layout: bullet
title: A protocol change updates the model
index: protocol
index_order: 20
index_text: A protocol change updates the TLA+ model in the same change.
---

When a commit changes the protocol, the commit must change the model.

<!-- background -->

**A protocol change updates the TLA+ model** in the same change
(section 6).
