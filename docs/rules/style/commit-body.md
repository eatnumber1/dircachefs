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

**Commit body**: wrapped at 72, says why. A bug fix or behavior change
quotes the failing-first run under a "Failing first" heading (about 30
bodies), then the model and test results. It ends with the model's
`Co-Authored-By` trailer naming the model that actually wrote the commit
(russ, 2026-10-18): a Haiku clerk writes `Co-Authored-By: Claude Haiku 5.5
<noreply@anthropic.com>`, a Sonnet implementer `Claude Sonnet 5.5`. The
Opus line in older bodies is an example, not a default. (History: Opus
5.5 x103, Sonnet 5 x90, Fable 5.1 x82, Sonnet 5.5 x34, Haiku 4.5 x5.)
A commit that weakens a test (deletes a test case or changes an expected
value) carries, beside the Co-Authored-By line, a `Weakens:` trailer with
the reason for russ to judge (russ, 2026-10-29: "yes";
docs/rules/process/test-weakening.md).
The `Reviewed-By:` trailers of a step's tip are land's, built from the
recorded review verdicts, never typed (`tools/agents/README.md`,
"review_verdict").
Never push.
