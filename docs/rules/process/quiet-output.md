---
id: rule-quiet-output
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: quiet-output
order: 10
layout: bullet
title: Quiet output
index: process
index_order: 190
index_text: Keep build and test output out of the context window: lanes run Bazel with `--config=agent`, the inner loop tests only changed targets, logs are read by grep, a subagent returns a summary (russ, 2026-10-18: "In general both pieces of advice are to keep bazel & test output out of the context window.").
---

**Keep build and test output out of the context window** (russ, 2026-10-18:
"In general both pieces of advice are to keep bazel & test output out of the
context window."). The two suggestions below are from an outside review russ
shared on 2026-10-18.
- Lanes run Bazel with `--config=agent`, so agents see only warnings,
  errors, failing tests and the exit status
  ([style 3](/docs/rules/style/everything-through-bazel.md)).
- The edit-compile-debug loop builds and tests only the targets it changes
  (`bazel test --config=agent //dcfs:foo_test`, or the one guest test), never
  `bazel test //...` or a repo-wide clang-tidy or style-checks run. Once before
  reporting, it runs the tiers its brief names (usually `--config=fast` for
  the affected packages plus `//tools/...`, and `--config=presubmit` for the
  affected targets); the coverage run is CI's unless the brief asks. That is
  the loop and the report, not the pre-merge tier: before the merge, the lane
  runs `bazel test --config=presubmit //...` whole, with no hand-picked
  targets, through `tools/agents/bazel_gate.py`, and `merge_lane` refuses a
  merge without its record
  ([broken main](/docs/rules/process/broken-main-blocks-merges.md)). The README
  test-tier rows describe the tiers, not this loop
  ([`test/qemu/README.md`](/test/qemu/README.md#test-tiers)).
- The edit loop checks style with
  `bazel run //tools:style_check -- <changed files or targets>` (clang-tidy
  and the matchers on those translation units, with the allowlist and
  configuration of the repo-wide test; a file that passes it passes
  `//tools:style_checks_test`). The repo-wide style test runs once before
  reporting, not after each edit: uncached it cost 8 to 10 minutes, and the
  17.2e final round ran it about 12 times in its edit loop.
- Before the gate, run `bazel test //tools:tree_checks`: it runs every test
  that judges the whole tree (style, format, repo shape, raw syscalls, the
  users lists, the test graph), including those a brief does not name, and a
  test of that kind that is missing from it fails
  `//tools:tree_checks_tree_test`. The test finds them in the build graph, not
  by name: a test whose `srcs` and `data` reach the source files of three or
  more packages (filegroups expanded, nothing else) is in the suite or has a
  row and a reason in `tools/tree_wide_tests.txt`, a list that only shrinks,
  for a test that reads the files it names and not the tree. Such a test's
  result is changed by files all over the tree and its cache key by most
  commits, which is why the suite runs them together; the line is three
  because the tests break there (788 span two packages, 7 span three,
  2026-12-17).
- Read a test log by capturing it to `.review/NAME.log` and using `grep` or
  `tail` on that copy, or search it under `bazel-testlogs` with the Grep
  tool; read a CI log with `grep` or `tail` on the failing target. Never
  `cat` a whole `test.log`, the `bazel-testlogs` tree or a `gh run log`
  (`gh run view --log-failed | grep ...`).
- Never pipe Bazel through `tail` or `head` in an `&&` chain
  ([`rule-no-pipe-bazel`](/docs/rules/process/no-pipe-bazel.md)).
- A subagent returns a summary, not raw output.
