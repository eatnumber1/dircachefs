---
id: rule-bazel-kvm
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
purpose: A Bazel server started without KVM silently falls back to slow emulation.
who: [everyone]
applies_when: You start a Bazel server that runs guest tests.
section: bazel-kvm
order: 10
layout: bullet
title: Bazel with KVM
index: process
index_order: 200
index_text: Run Bazel with `/dev/kvm`, never pipe it through `tail`, `head` or `grep` in an `&&` chain, and shut down servers you started in temporary worktrees.
---

When a machine has KVM, an agent must run Bazel with KVM. When a Bazel server
lacks KVM, the agent must stop the Bazel server.

<!-- background -->

Run Bazel with access to `/dev/kvm`. The login session has the `kvm` group
directly, so `sg kvm` is no longer needed anywhere (russ, 2026-10-11). A
Bazel server started without KVM silently falls back to emulation:
`bazel shutdown` first when switching.

A cloud container has no KVM. There the guests run by emulation, or on
BuildBuddy's executors (`--config=remote`), and nothing falls back unseen.
