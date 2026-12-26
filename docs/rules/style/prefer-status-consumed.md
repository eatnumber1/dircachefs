---
id: rule-prefer-status-consumed
kind: local
mechanized: none
audience: [author, style-review]
strength: guidance
section: 1.6a
order: 80
layout: bullet
title: Prefer a Status consumed by its statement
index: style
index_order: 950
index_with: adl-hooks-hidden-friends
---

The statement that makes a `Status` should consume the `Status`.

<!-- background -->

**Prefer a `Status` consumed by the statement that makes it**
(preference, not a rule; russ: "Sometimes you need to do something in
between, but prefer other constructs if possible").
`RETURN_IF_ERROR(f())`, `ASSIGN_OR_RETURN`, `RET_CHECK`. A
`Status` variable that outlives one statement, and a ladder of
`if (status.ok())`, is the failure path written by hand and hides which
call failed; reach for it only when something must happen between the
failure and the return that a `Cleanup` cannot express, and say what.
