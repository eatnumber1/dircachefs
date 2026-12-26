---
id: rule-binary-choice-needed
kind: local
mechanized: none
audience: [correctness, orchestrator]
strength: rule
section: binary-choice-needed
order: 30
layout: block
title: Check whether either option is needed before ruling a choice
index: process
index_order: 780
index_text: Before ruling a binary choice, check whether either option is needed at all (russ, 2026-10-29: "I agree with your rule adjustments.").
---

Before an agent chooses an option, the agent must check whether a property
needs the option.

<!-- background -->

**Before a binary choice is ruled, check whether either option is needed.** A
choice between two mechanisms is often a choice between two things nothing
needs, so the ruling should first ask whether the property needs either one.

Why: the Debian rootfs debate weighed a guest image against a host extract
path. Neither was needed for the property that mattered (that the extract
writes a tree that matches the tar). russ agreed with the rule adjustments on
2026-10-29.

How to apply: the reviewer asks, for each option in a choice, which property
it is the only way to check. If neither is, the answer is to drop both, and a
ruling on which to keep waits.
