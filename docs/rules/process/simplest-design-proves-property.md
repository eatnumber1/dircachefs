---
id: rule-simplest-design-proves-property
kind: local
mechanized: none
audience: [author, correctness, orchestrator]
strength: rule
section: simplest-design-proves-property
order: 40
layout: block
title: The simplest design that proves the property
index: process
index_order: 785
index_text: At design review, ask whether this is the simplest design that proves the property (russ, 2026-10-29: "I agree with your rule adjustments.").
---

A design must be the simplest design that proves the property. The author of a
larger design must state the reason for the larger design.

<!-- background -->

**At design review, ask: is this the simplest design that proves the
property?** A design that adds an image, a guest or a second path to prove
what a smaller one proves is over-built.

Why: the Debian lane rootfs slice 2 added an ext4 image and a guest test where
a tiny synthetic root through the real extract path proves the same property.
russ agreed with the rule adjustments on 2026-10-29.

How to apply: at design review, the author names the property and the smallest
design that shows it. If a larger design is kept, the note says what the small
one cannot show.
