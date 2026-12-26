---
id: rule-cheapest-environment
kind: local
mechanized: none
audience: [author, correctness, orchestrator]
strength: rule
section: cheapest-environment
order: 10
layout: block
title: Test the production path in the cheapest environment
index: process
index_order: 770
index_text: Each test exercises a production path, in the cheapest environment that shows its property: host-static, a QEMU guest, or host acceptance (russ, 2026-10-29: "I agree with your rule adjustments.").
---

A test must cover a production path. A test must run in the cheapest
environment that shows the property.

<!-- background -->

**Each test exercises a production path, and it runs in the cheapest
environment that shows the property it checks: host-static (no kernel), a
QEMU guest, or the host acceptance check (see the host acceptance rule).** A
test that exercises a path production never takes is a detour, however cheap
it looks.

Why: a slice of the Debian lane rootfs (F207 slice 2) built an ext4 image and
a guest test for it. Production never mounts that image: the extract path
writes the tree directly. The test proved a property of a path no lane takes,
and it cost a guest run per check. The check that matters goes through the
real extract path, on a small synthetic root. russ agreed with the rule
adjustments on 2026-10-29.

How to apply: before a test is written or dispatched, name the production
path it exercises (the design note's step, see the design-note rule) and the
cheapest environment that shows the property. Ask the question in the
orchestrator's before-dispatch checklist and the reviewer's checklist.
