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
index_text: Every Bazel invocation in the repository's tools, CI and tests goes through the Bazel wrapper, so its disk-space check and the pre-merge record hold (russ, 2026-10-31: "Ok to your rule", relayed by Main; the queue was deleted by russ, 2026-12-19).
---

**Every Bazel invocation in the repository's tools, CI and tests goes through
the Bazel wrapper, so its disk-space check and the pre-merge record hold.** A
script or tool that runs Bazel runs it as
`python3 -I tools/agents/bazel_gate.py bazel ...`: the wrapper refuses a
command that may run an action while the output base's disk is short of space
(F1109), and it writes the record of the pre-merge run that the merge reads.
It queues nothing and limits nothing (russ, 2026-12-19: "Delete the queue.";
"Keep it mandatory"). The check is always on: it has no switch (F214), so a CI
runner runs the same commands under it.

A program that runs Bazel plain is a client nothing covers. The check reads the
command position of a shell or workflow line and the first element of a Python
or C++ argv. A program held in a variable, or a command built from a string the
check does not see, is routed by hand. `tools/repo_shape_bazel_clients.txt`
lists the files that run Bazel another way, each with its reason; the list only
shrinks.

Reasoning: a client outside the wrapper skips the disk check that keeps a full
output base from failing every run with ENOSPC (F1109), and its pre-merge run
leaves no record. The check names each such file and line.

russ, 2026-10-31: "Ok to your rule" (relayed by Main, which had the proposal
from the orchestrator on 2026-10-31).
