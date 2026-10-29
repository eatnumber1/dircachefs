---
id: rule-design-note-path
kind: local
mechanized: none
audience: [author, correctness, orchestrator]
strength: rule
section: design-note-path
order: 20
layout: block
title: Design notes describe the production path before slicing
index: process
index_order: 775
index_text: A design note describes the production path end to end before it is sliced, and each slice names the step of that path it builds or tests (russ, 2026-10-29: "I agree with your rule adjustments.").
---

**A design note describes the production path end to end before it is
sliced, and each slice names the step of that path it builds or tests.**

Why: the Debian lane rootfs slice 2 was sliced before its path was written
down, and the ext4 image and guest test it added were not a step production
takes. A written path makes each slice's place visible, so a step with no
production caller shows up before anyone builds it. russ agreed with the rule
adjustments on 2026-10-29.

How to apply: a design note lists the path from the first input to the last
output (for the lane rootfs, the tar, the extract, the mount, the launch). Each
slice's text names the step it builds or tests. A slice that names no step is
sent back before dispatch.
