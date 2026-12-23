---
id: rule-no-pipe-bazel
kind: local
mechanized: //tools/agents:bash_guard_test
audience: [author, orchestrator]
strength: rule
section: no-pipe-bazel
order: 10
layout: bullet
title: No pipe bazel
index: process
index_order: 210
index_with: bazel-kvm
---

Never pipe Bazel through `tail`, `head` or `grep` in an `&&` chain (the
pager's status hides a failure): `set -o pipefail` first, or a separate
command; bash_guard refuses it.

<!-- background -->

Never pipe Bazel through `tail`/`head` in an `&&` chain.
`tools/agents/bash_guard.py` refuses `bazel ... | tail`, `| head` and
`| grep` when an `&&` follows the pipe; `set -o pipefail` first, or a
separate command, is allowed. The pipe makes the pager's status the
pipeline's, so `bazel test ... | tail -1 && git commit` commits when the
tests fail (the 17.2e final round's Bazel log had about 35 such pipes).
