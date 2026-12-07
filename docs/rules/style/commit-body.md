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
slice: [evidence]
index: style
index_order: 690
index_with: commit-subject
---

**Commit body**: wrapped at 72, says why. A bug fix or behavior change
quotes the failing-first run under a "Failing first" heading, then the
model and test results. Lines the body quotes byte for byte from a capture,
under [evidence from
captures](/docs/rules/process/evidence-from-captures.md), are exempt from
the wrap, as fenced code is in Markdown
([Markdown style](/docs/rules/style/markdown-style.md)), since a byte-exact
excerpt cannot be wrapped (Main's ruling, 2026-11-28, not russ's words;
row F1275). Each such line is indented (it starts with a space, a tab or
`>`), which `.github/ci/commit_subjects.sh` exempts from the 72 columns
(Main, 2026-11-28, row F1275). A commit body's final trailer block
includes the model's `Co-Authored-By` trailer naming the model that
actually wrote the commit (russ, 2026-10-18, on the model; the block it
stands in is Main's ruling, 2026-12-04, not russ's words, row F1364): a
Haiku clerk writes
`Co-Authored-By: Claude Haiku 5.5 <noreply@anthropic.com>`, a Sonnet
implementer `Claude Sonnet 5.5`. Other trailers may stand in that block
before or after it, such as the `Claude-Session:` line the harness adds
after it (row F1364). `.github/ci/commit_subjects.sh` requires the
`Co-Authored-By` line in the final trailer block of an agent commit, as
`git interpret-trailers --parse` reads it, and accepts other trailers
beside it, a `Claude-Session:` line at any width and any other within 72
columns unless it holds a URL.
A commit that weakens a test carries a `Weakens:` trailer
(docs/rules/process/test-weakening.md).
The `Reviewed-By:` trailers of a step's tip are land's, built from the
recorded review verdicts, never typed (`tools/agents/README.md`,
"review_verdict").
Never push.
