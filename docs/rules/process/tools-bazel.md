---
id: rule-tools-bazel
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
purpose: A machine needs nothing installed to build dcfs (russ, 2026-12-27: "I want the repo entirely self-contained").
who: [everyone]
applies_when: You run Bazel.
section: bazel-kvm
order: 5
layout: bullet
title: Bazel is tools/bazel
index: process
index_order: 199
index_text: Start Bazel as `tools/bazel` (russ, 2026-12-27: "Can we have agents run tools/bazel instead?").
---

Each Bazel command must run through `tools/bazel`.

<!-- background -->

`tools/bazel` gets the pinned launcher itself and checks its hash, so that a
machine needs nothing installed (russ, 2026-12-27: "Can we have agents run
tools/bazel instead? I want the repo entirely self-contained"). A person who has
Bazelisk may run `bazel`, which starts the same script. Where a shared rule says
`bazel`, it is `tools/bazel` here.
