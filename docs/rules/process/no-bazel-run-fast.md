---
id: rule-no-bazel-run-fast
kind: local
mechanized: //tools/agents:bash_guard_test
audience: [author, orchestrator]
strength: rule
section: no-bazel-run-fast
order: 10
layout: bullet
title: No bazel run fast
index: process
index_order: 220
index_text: Never `bazel run --config=fast` (a test-only config) and never `git reset --hard` on a tree with uncommitted changes (plan step 25.67, russ approved 2026-10-20: "Yes I agree. Also adopt the other ideas ..."); a PreToolUse hook on Bash, `tools/agents/bash_guard.py`, refuses these, `pkill -f` and `pgrep -f` of your own command line, Bazel in the main checkout from a lane agent, and the `&&` pipe above.
---

Never `bazel run --config=fast` (it is defined only for `test`); hand the flag
to a tool after `--`:
`bazel run //tools:some_tool -- --bazel_flag=--config=fast`.

<!-- background -->

Never `bazel run --config=fast`: `fast` is defined only for `test`
(`test:fast` in `.bazelrc`), so `bazel run` fails with an undefined config.
To hand the flag to a tool, put it after `--`
(`bazel run //tools:some_tool -- --bazel_flag=--config=fast`).
Source: plan step 25.67, which russ approved on 2026-10-20 ("Yes I agree.
Also adopt the other ideas ..."); `tools/agents/bash_guard.py` enforces it.
