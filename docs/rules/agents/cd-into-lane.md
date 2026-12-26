---
id: rule-cd-into-lane
kind: local
mechanized: none
audience: [author]
strength: rule
purpose: A command run from the main checkout leaves files there or builds the wrong tree.
who: [everyone]
applies_when: You run a command in a lane.
section: cd-into-lane
order: 10
layout: bullet
title: Run in your lane
index: process
index_order: 40
index_with: lane-clones
---

An agent must run each command in the lane of the agent.

<!-- background -->

Agents' shells start in the main checkout. An agent must `cd` into its
lane at the start of every command; a forgotten `cd` once left a
downloaded fakeroot source tree in the main checkout (2026-10-05). A Bazel
command run from the main checkout starts a server there and builds the
wrong tree (2026-10-06).
