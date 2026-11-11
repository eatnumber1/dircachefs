---
id: rule-no-bash-bazel-cache
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: no-bash-bazel-cache
order: 10
layout: block
title: No Bash on the Bazel cache
index: process
index_order: 156
index_text: Read anything under ~/.cache/bazel or bazel-testlogs only with the Read or Grep tool, never with a Bash command (cp, cat, find, grep, ls ...); `tools/agents/bash_guard.py` refuses it (Main's ruling in F272, 2026-10-28).
---

**No Bash on the Bazel cache** (Main's ruling of 2026-10-28 in
[F272](/docs/plan/followups/F272.tsv)): a Bash command whose arguments or
redirections name a path at or under `~/.cache/bazel` or a path component
`bazel-testlogs` is refused, after `~`, `~name`, `$HOME`, `..` and the
command's directory are resolved and a glob is taken to match
(`cd ~/.cache && cat bazel/x` is refused), whatever the command (`cat`,
`cp`, `mv`, `find`, `grep`, `rg`, `ls`, `head`, `tail`, `less`, `sed`,
`awk`, `tar`, `wc`, `diff` and the rest), inside pipelines and `&&` chains
too, and in the script of `sh -c`,
`bash -c` and `eval`. Read such a file with the Read or Grep tool; to keep a
test log, capture it at test time with
`bazel test --test_output=errors TARGET >| .review/NAME.log 2>&1`.

Not refused: `bazel` and `bazelisk`, run through `bazel_gate.py` or not, which
take such paths as flags such as `--output_base` (a redirection on them is
still checked); `cd`; the arguments of `echo` and `printf`, unless they are in
a pipeline; the message of `git` and `gh` (`-m`, `--message`, `-b`, `--body`,
`-t`, `--title`); and any argument with white space in it that does not start
like a path (`/`, `~`, `$HOME`, `${HOME}`, `./`, `../` or `bazel-testlogs/`),
which is text. A quoted word without white space, such as `"bazel-testlogs"`,
cannot be told from a path and is refused; use the Grep tool. A different
directory (`~/.cache/bazelisk`, `my-bazel-testlogs-notes.txt`) is not the
cache: the check compares whole path components.

`tools/agents/bash_guard.py` enforces it and `//tools/agents:bash_guard_test`
covers it. Foreman puts the rule's one sentence (bash_guard's `RULE_SUMMARY`)
in every worker prompt.

A worker ran `cp` on `_coverage_report.dat` under `~/.cache/bazel` and then a
Bash `find` over it (F207-cov), the second denial of this kind since F256 put
the sentence in every prompt; four workers in one week were denied for copying
a test log out of `bazel-testlogs` (F256). A prompt line was not enough, so
the hook refuses the command before it runs, with the fix in the message.
