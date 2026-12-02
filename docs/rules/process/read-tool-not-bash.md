---
id: rule-read-tool-not-bash
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: read-tool-not-bash
order: 10
layout: bullet
title: Read tool, not Bash, to print a file
index: process
index_order: 531
index_text: Read a file with the Read tool, not a Bash command whose only output is the file's text (cat, head, tail, less, more, sed -n), since sessions with no approval surface refuse Bash reads (Main, 2026-12-01, row F1313).
---

**Read a file with the Read tool, not a Bash command that prints it**
(Main, 2026-12-01, row F1313: "Read files with the Read tool, not cat, sed
or head in Bash; sessions with no approval surface refuse Bash reads.").

In Church's reading (2026-12-01, not Main's words):

- It binds every agent: Main, coordinators, workers and reviewers, in any
  harness, as the rules beside it do. A session with no one to approve its
  calls is refused a Bash call that reads a file even when the file is one
  it may read, and a refusal stops it ([stop on
  denial](/docs/rules/process/stop-on-denial.md)). Its audience is authors
  and the orchestrator only because a reviewer cannot see from a diff how
  its author read files, so no review checks it.
- It covers a Bash command whose only output is a file's text: `cat`,
  `head`, `tail`, `less`, `more`, or `sed -n` without `-i`, run on a file
  and not piped or redirected. A command that computes from a file
  (`grep`, `wc`, `diff`, `git`) stays in Bash.
- A check is row F1315: a `tools/agents/bash_guard.py` rule that refuses
  such a command, with its `RULE_SUMMARY` line.

Why (Main's account, row F1313): in the week before 2026-12-01, three
coordinators (Hopper, Floyd and Milner) were refused Bash reads or copies
of files they were allowed to read, and stopped.
