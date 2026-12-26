---
id: rule-moved-names-redecided
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: moved-names-redecided
order: 10
layout: block
title: Moved names redecided
index: process
index_order: 680
index_text: Review checks that each name moved to a new home or a wider audience still fits it (russ, 2026-10-19: "Agreed").
---

When a commit moves a name, the reviewer must check whether the name fits the
new home.

<!-- background -->

**Moved names are re-decided** (russ, 2026-10-19: "Agreed"): when code
   moves to a new home or a wider audience, the review checks that each
   moved name still fits there. `DCFS_TEST_CONCAT` was born file-local in 1.3,
   was pasted into six more test files through 12.2b, moved verbatim into
   `dcfs/testonly` in 25.1 and was approved as-is in 25.58.
