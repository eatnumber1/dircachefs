---
id: rule-sanitizers-do-not-block
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: sanitizers-do-not-block
order: 10
layout: block
title: Sanitizer runs do not block steps
index: process
index_order: 240
index_text: Sanitizer runs do not block a step (russ, 2026-10-06).
---

When a commit changes C++, the author must run the affected tests with
`--config=asan`. A change must not wait for the full asan suite. When a
sanitizer finds a defect, an agent must fix the defect before new work.

<!-- background -->

ASan (and later UBSan) suites are slow, so they are not part of a step's
"done" criteria:
- A step's agent runs the step's own tests (plain and, if the step
  touches C++, those targets under `--config=asan`) and the plain full
  suite, then reports. It does not wait for a full ASan suite.
- The orchestrator merges on a green plain suite and starts the full ASan
  suite on the merged commit in the background (in a lane checked out at
  `main`), while lanes move on to their next steps.
- A sanitizer failure becomes the next step for that area, test first,
  ahead of new work. Every sync point requires the full ASan suite green
  on the commit being synced.
- While a long Bazel command runs, an agent may do non-Bazel work (reading,
  writing code or docs for the same step); one checkout runs one Bazel
  command at a time.
