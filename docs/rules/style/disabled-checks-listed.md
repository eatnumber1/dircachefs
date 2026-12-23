---
id: rule-disabled-checks-listed
kind: local
mechanized: repo_shape:disabled_checks_listed
audience: [author, style-review]
strength: rule
section: 4
order: 120
layout: bullet
title: A disabled check is a documented limitation
index: tests
index_order: 70
index_with: guest-scripts-used
---

Name every `disabled NAME` guest check as `DISABLED_NAME` in the Limitations
section of `README.md`.

<!-- background -->

**A disabled guest check is a documented limitation** (step 26.13, commit
218891b8): every `disabled NAME ...` check of the guest scripts is named
as `DISABLED_NAME` in the Limitations section of `README.md`, so a gap
that a user can meet is never only in a test script.
`//tools:repo_shape_test` refuses a disabled check that README.md does not
name.
