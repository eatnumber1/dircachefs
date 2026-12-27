---
id: rule-commit-body
kind: local
mechanized: none
audience: [author, style-review, fact-check]
strength: rule
section: 7
order: 60
layout: bullet
title: Commit body
index: style
index_order: 690
index_with: commit-subject
---

A commit body must state the reason of the change. Each unquoted line of a
commit body must fit 72 columns. Only the final trailer block may hold a
trailer.

<!-- background -->

**Commit body**: wrapped at 72, says why. A bug fix or behavior change
quotes the failing-first run under a "Failing first" heading, then the
model and test results. Lines the body quotes byte for byte from a capture,
under evidence from
captures, are exempt from
the wrap, as fenced code is in Markdown
([Markdown style](/docs/rules/style/markdown-style.md)), since a byte-exact
excerpt cannot be wrapped (Main's ruling, 2026-11-28, not russ's words;
row F1275). Each such line is indented (it starts with a space, a tab or
`>`), which `//tools:commit_subjects` exempts from the 72 columns
(Main, 2026-11-28, row F1275). A commit body's final trailer block
includes the model's `Co-Authored-By` trailer naming the model that
actually wrote the commit (russ, 2026-10-18, on the model; the block it
stands in is Main's ruling, 2026-12-04, not russ's words, row F1364): a
Haiku agent writes
`Co-Authored-By: Claude Haiku 5.5 <noreply@anthropic.com>`, a Sonnet
implementer `Claude Sonnet 5.5`. Other trailers may stand in that block
before or after it, such as the `Claude-Session:` line the harness adds
after it (row F1364). Every commit, human or agent, has a
`Co-Authored-By` line in its final trailer block (russ, 2026-12-10); a
human commit with no co-author writes `Co-Authored-By: N/A`. Its value
is `N/A` or `Name <address>`. The trailer keys `Weakens`,
`Russ-approved` and `Co-Authored-By` are read from
the final trailer block only, so one that starts a line elsewhere is
refused by `//tools:commit_subjects`. `//tools:commit_subjects` checks
that line in the final trailer block, as
`git interpret-trailers --parse` reads it, and accepts other trailers
beside it, a `Claude-Session:` line at any width and any other within
72 columns unless it holds a URL. CI judges only the commits of the
pushed or pull request range, and the commit-msg hook only the message
being written, so history keeps its old messages.
A commit that weakens a test carries a `Weakens:` trailer
(docs/rules/process/test-weakening.md).
Every agent pushes its own branches, and nobody pushes `main`.
