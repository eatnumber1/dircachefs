---
id: rule-release-on-own-error-paths
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 1.6a
order: 55
layout: block
title: A function releases what it acquired on its own error paths
slice: [errors]
index: code
index_order: 215
index_text: A function that acquires a resource releases it on its own error paths, and a fault that only today's callers mask is still a finding (russ, 2026-11-18: "Add the rule").
---

**A function that acquires a resource releases it on every path by which it
fails** (russ, 2026-11-18, answering "Should we add a rule making this a
finding?": "Add the rule"; row F1098). A resource is anything the function must
give back: a file descriptor, a lock, a mapping, a temporary file, a child
process, a started thread, proxy or server. Between acquiring it and handing it
to its caller (or releasing it on success), the function releases it before it
returns an error or lets an exception out, whatever the error is.

- In C++ the resource is held by a type whose destructor releases it (RAII), or
  its undo is an `absl::Cleanup` declared right after it and cancelled where the
  caller takes it over
  ([undo is an absl::Cleanup](/docs/rules/style/undo-is-cleanup.md)). Every
  `RETURN_IF_ERROR`, `ASSIGN_OR_RETURN` and `return status;` after the
  acquisition then releases it with no code of its own; a Status path that
  returns past a raw handle with no owner leaks it.
- In Python the release is in a `with` block, a `try`/`finally`, or an
  `except BaseException:` that releases and re-raises. An `except` that names a
  narrower class releases only on the errors it names:
  `except FileNotFoundError: self.proxy.stop(); raise` leaves the proxy running
  on a `FileExistsError`. Narrowing an `except` around a release is therefore a
  behavior change on every other error, and is reviewed as one.

**A fault that only today's callers mask is still a finding.** "The caller calls
`stop()` anyway" is no release: the function's contract is its own, a new caller
or a test that skips that cleanup gets the leak, and no reviewer can check every
caller. The reviewer names the error path and the resource, and the finding
blocks like any other
([every finding blocks](/docs/rules/process/every-finding-blocks.md)).

Why: on Knuth's corpus-3 screen, item s08 (seed 61732ae4d1-19, py-except-narrow)
narrowed `start()`'s `except OSError: self.proxy.stop(); raise` to
`except FileNotFoundError`, so a stale token file's `FileExistsError` left the
proxy running until the caller's own `stop()`. All three Claude correctness
reviewers saw it and called it non-blocking, because no rule named it.

Mechanized: not yet. The C++ part is review's: no check tells a resource from
any other value. The Python part's commonest shape, a release and a bare `raise`
in an `except` narrower than `BaseException`, can be found from the syntax tree;
that check is row F1099.
