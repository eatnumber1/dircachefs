---
id: rule-no-direct-test-run
kind: local
mechanized: //tools/agents:bash_guard_test
audience: [author, orchestrator]
strength: rule
waits_for: [F568]
section: no-direct-test-run
order: 10
layout: block
title: No direct test run
index: process
index_order: 158
index_text: Run a test only through Bazel (`python3 -I tools/agents/bazel_gate.py bazel test //pkg:target`), never a `*_test.py`, `*_test.sh` or test binary directly, nor `pytest` or `python3 -m unittest`; `tools/agents/bash_guard.py` refuses it (Main's ruling in F796, 2026-11-07).
---

Run a test only through Bazel
(`python3 -I tools/agents/bazel_gate.py bazel test //pkg:target`), never a test
script or binary, `pytest` or `python3 -m unittest` directly; bash_guard refuses
it.

<!-- background -->

**No direct test run** (Main's ruling of 2026-11-07 in
[F796](/docs/plan/followups/F796.tsv), on the stray row `api_credit_test` wrote to
the real `~/.cache/dcfs` ledger): a Bash or Monitor command that runs a test
outside Bazel is refused. That is `python3 tools/agents/x_test.py` (any
`python`, with options, in a pipeline, `&&` chain, `sh -c` script or after
`time`, `nohup` or `env`), `bash x_test.sh`, `./tools/x_test.py`, a test
binary (`./bazel-bin/dcfs/foo_test`, `/abs/path/foo_test`), `pytest`, and
`python3 -m unittest` or `-m pytest` or `-m pkg.x_test`. The message names the
fix: `python3 -I tools/agents/bazel_gate.py bazel test //pkg:target`.

Why:
[everything goes through Bazel](/docs/rules/style/everything-through-bazel.md)
was a sentence an agent could break. Bazel gives every test `HOME=$TEST_TMPDIR`
(measured on 2026-11-07, sandboxed and with `--spawn_strategy=local`) and a
clean environment, so a test that forgets a path flag writes into a directory
nobody reads. Run directly, the same test has the shell's `HOME`, and
`api_credit_test` appended a row to the real credit ledger. The `.bazelrc` line
`--test_env=HOME=...` that was proposed first could not have caught this: the
run was not under Bazel.

Not refused: reading, editing, listing or committing a test file (`cat`,
`git add`, `wc`), `bazel test` and `bazel run` through the gate,
`echo python3 x_test.py` (text), and a Python script whose name does not end
in `_test` (the direct `python3 -I tools/repo_shape.py` route stays until
F568).

`tools/agents/bash_guard.py` enforces it and `//tools/agents:bash_guard_test`
covers it. The guard is the Claude Code `PreToolUse` hook on Bash and Monitor;
the OpenCode and agy adapters are F350's, and agy's gap is F621 (russ,
2026-11-07: "Ok to the temporary gap."), so the gap for the rule is recorded
there and not here.
