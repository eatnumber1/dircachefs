---
id: rule-release-on-own-error-paths
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 1.6a
order: 55
layout: bullet
title: Release on a function's own error paths
slice: [errors]
index: code
index_order: 215
index_text: A function that acquires a resource releases it on its own error paths (russ, 2026-11-18: "Add the rule"; its scope, every resource in C++ and Python, is Main's reading, message 677); a fault that only today's callers mask is still a finding (Main's reading, message 677).
---

**A function releases what it acquired on its own error paths** (russ,
2026-11-18: "Add the rule", answering "Should we add a rule making this a
finding?" about one Python handler narrowed around a release; the scope below,
every resource and both languages, and its last clause are Main's reading,
message 677, row F1098; the first bullet's definition of handing over is the
rules foreman's, answering review message 679). A resource is anything the
function must give back: a file descriptor, a lock, a mapping, a temporary
file or directory, a child process, a started thread, proxy or server. From
the acquisition until the function returns successfully, every path by which
it fails, a returned error or an exception of any kind, releases it first:
- **Handing over is the successful return.** Storing the resource in `self`, a
  member or an out-parameter before a failing return does not hand it over, so
  that path still releases it: a `start()` that stored its proxy in
  `self.proxy` and then raises stops it. An option by which the caller asks to
  keep the resource (`SandboxRun::keep_scratch` in
  `tools/agents/lane_acceptance_runner.h`) is a handing over the caller asked
  for: the function's contract names the option, and without it every path
  releases.
- **In C++** kernel resources are owned from creation
  ([function names](/docs/rules/style/function-names.md), RAII at creation)
  and an undo is an `absl::Cleanup`
  ([undo is an absl::Cleanup](/docs/rules/style/undo-is-cleanup.md)); this
  rule adds that a Status path past any other resource held raw is a finding.
- **In Python** the release is in a `with`, a `finally` or a handler that
  catches everything
  ([Python's terms](/docs/rules/style/python-release-on-error.md)).
- **A fault that only today's callers mask is still a finding.** "The caller
  calls `stop()` anyway" is no release: the function's contract is its own, a
  new caller or a test that skips that cleanup gets the leak, and no reviewer
  can check every caller. The reviewer names the error path and the resource,
  and the finding blocks like any other
  ([every finding blocks](/docs/rules/process/every-finding-blocks.md)).

Why, as Main reports it (message 677; the screen's questions and the
reviewers' verdicts are in no committed file): on Knuth's corpus-3 screen, the
item seeded 61732ae4d1-19 (py-except-narrow) narrowed `start()`'s
`except OSError: self.proxy.stop(); raise` to `except FileNotFoundError`, so a
stale token file's `FileExistsError` left the proxy running until the caller's
own `stop()`; all three Claude correctness reviewers saw it and called it
non-blocking, because no rule named it. The `start()` on main that matches the
seed, `tools/agents/api_route.py`'s, is itself short of this rule: its
`except OSError` is narrower than one that catches everything (a
`KeyboardInterrupt` leaves the proxy running), and the `os.fdopen` and the
token's write after it are under no handler at all, so an `ENOSPC` or `EIO`
there leaves the proxy running and the token file behind. Row F1099 fixes all
of that `start()`: after `self.proxy.start()`, any failure of any kind stops
the proxy, closes the token fd if `fdopen` has not taken it, and removes the
token file the run made, then re-raises. The row also lists the other existing
handlers its check matches, and fixes or allowlists each before the check
lands. Until then that `start()` is a known breach on main, not a precedent:
the rule applies to every change from the day it lands, and a change that
touches `start()` meets it.

Mechanized: not checked by a tool; by construction for kernel resources, which
only owning types hold (function names, and
[no raw syscalls](/docs/rules/style/no-raw-syscalls.md)). A non-kernel
resource held raw is review's, and so is the Python clause, which row
F1099's check will cover in part.
