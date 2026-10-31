---
id: rule-every-bazel-client-through-the-gate
kind: local
mechanized: repo_shape:bazel_through_the_gate
audience: [author, orchestrator]
strength: rule
section: every-bazel-client-through-the-gate
order: 20
layout: block
title: Every Bazel client goes through the gate
index: process
index_order: 431
index_text: Every Bazel invocation in the repository's tools, CI and tests goes through the Bazel gate, so the machine-wide limit on concurrent Bazel runs holds (russ, 2026-10-31: "Ok to your rule", relayed by Main).
---

**Every Bazel invocation in the repository's tools, CI and tests goes through
the Bazel gate, so the machine-wide limit on concurrent Bazel runs holds.** A
script or tool that runs Bazel runs it as
`python3 -I tools/agents/bazel_gate.py bazel ...`, so its CPUs are admitted
like any other client's. The gate is always on: it has no switch (F214), so a
CI runner runs the same commands under it.

A `bazel run` lets go of its units before its program does (F237d), so a
program that runs Bazel plain is a client nothing covers. The check reads the
command position of a shell or workflow line and the first element of a Python
or C++ argv. A program held in a variable, or a command built from a string the
check does not see, is routed by hand. `tools/repo_shape_bazel_clients.txt`
lists the files that run Bazel another way, each with its reason; the list only
shrinks.

Reasoning: the gate model (`formal/README.md`, "The gate model") found that a
client outside the gate can exceed the limit it is meant to hold. The check
names each such file and line, so the model's findings are checked on the
code, not on memory.

russ, 2026-10-31: "Ok to your rule" (relayed by Main, which had the proposal
from the orchestrator on 2026-10-31).
