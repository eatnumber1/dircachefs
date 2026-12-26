---
id: rule-status-or-log
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.7
order: 30
layout: block
title: Return a failed Status or log, never both
index: style
index_order: 430
index_text: Return a failed Status or log, never both; log levels (russ, 2026-10-08).
---

A function must not log a returned error. When code consumes an error, the code
must log the error once. A log line must hold the `Status` instead of the
message of the `Status`.

<!-- background -->

**Return a failed Status or log, never both.** A function that returns a
non-OK status does not also log it: its caller, or that caller's caller,
logs it with more context, so logging in both places prints the same
failure twice, the inner line with less context. Two exceptions:
1. The outermost caller of a request, the FUSE operation handler that
   turns a status into an errno reply (`FuseRequest::ReplyFailure`), logs
   `ERROR` for an error dcfs produced, and does not for one forwarded from
   the backing filesystem (`ENOENT` from the backing is the answer, not a
   dcfs failure; `--v=2` shows the reply).
2. A fire-and-forget path with no caller to return to (a `Release` after
   the reply, `main`'s shutdown, a destructor) logs what it could not do
   and returns nothing.

A status that is consumed (retried, turned into "unknown", or ignored on
purpose) is logged where it is consumed, once.

The status goes into the line whole (`LOG(ERROR) << status`, `StrCat(what,
": ", status)`), never as `status.message()`: 1.6, "A Status is never
dropped from a message".
