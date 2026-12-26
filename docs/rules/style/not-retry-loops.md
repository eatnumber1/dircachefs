---
id: rule-not-retry-loops
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 1.12
order: 50
layout: bullet
title: What is not a retry loop
index: code
index_order: 450
index_with: backing-syscalls-only-in-backing
---

Code may restart an interrupted syscall. A test may repeat an operation.

<!-- background -->

**Not retry loops:** restarting a syscall the kernel asked to restart
(`EINTR` when the caller has not cancelled); the kernel's own revalidation
retry of a failed open; an application retrying a request dcfs answered
`EAGAIN` (that is the client's choice); a test that repeats an operation
because repetition is its subject.
