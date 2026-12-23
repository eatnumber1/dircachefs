---
id: rule-status-never-dropped
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.6
order: 70
layout: block
title: A Status is never dropped from a message
index: style
index_order: 390
index_with: status-messages
---

Always put the whole failed Status into the message that replaces it
(`absl::StrCat("open ", path, ": ", status)`, `LOG(...) << status`), never
`status.message()`, and never rebuild a Status from its parts; serialize one
only with `SerializeStatus`/`ParseStatus`. A Status that is itself the answer
(an fsck finding, a benchmark skip) goes through `StatusToString`, and fixed
text is never used where a failed Status is in hand. The matchers status_dropped
and status_message refuse part of this.

<!-- background -->

**A Status is never dropped from a message** (russ, 2026-10-17: "*ALWAYS*
include the Status if you have one in the message. Dropping a Status without
logging or returning it silently suppresses the root cause of errors! Also an
aside: Status implements AbslStringify. So it should be `StrCat("open ",
path, ": ", status)`.").

There are three kinds of message (russ: "there's three types of messages: 1. I
succeeded in doing the thing 2. I failed in doing the thing 3. The infrastructure
underneath me failed ... It's really 3 where the full debugging payload for a
Status comes into play"; and "finding a corrupt database is fsck working, not
failing. So `.ToString()` or even `.message()` is appropriate (assuming Status
is warranted at all)"):
1. **Success**: I succeeded in doing the thing.
2. **Domain outcomes**: I failed in doing the thing (fsck findings, benchmark
   skips). These stop carrying a Status where practical: fsck findings become
   plain results (the `CacheReport`'s words), and benchmark skips say what could
   not be measured. Where a lower layer's `Status` is itself the domain answer,
   convert it through one helper, `StatusToString(const absl::Status&)`
   returning its `.message()`, which the `status_message` matcher exempts;
   nothing else calls `.message()`.
3. **Infrastructure failures**: The infrastructure underneath me failed. A
   failed `Status` that is not returned is logged or put into the message that
   replaces it, whole: `absl::StrCat(what, ": ", status)` or `LOG(...) <<
   status`, for a `StatusOr` its `.status()`, keeping the whole Status with its
   full debugging payload in logs and in report lines alike. In one-line
   console output where the trace cannot be split across lines (the invariant
   checker), `status.ToString()`.

Never call `status.message()` directly, which drops the code and payloads (the
errno); and never use fixed text (`SkipWithError("open failed")`) where a
status was an infrastructure failure in hand. Tests assert on a status with
`StatusIs(code, message_matcher)`, not on `.message()`. Mechanical: the
`status_message` matcher (`tools/style_matchers/status_message.query`) refuses
every call of `absl::Status::message()` in `dcfs/`, `tools/` and `bench/`, with
no allowlist except `StatusToString(const absl::Status&)` and `SerializeStatus`
(`dcfs/testonly/status_wire`). Serializing a Status is an allowed use, but a
Status carries payloads that must survive, so there is one place that serializes
a Status (russ, 2026-10-18: "I'd rather we have one place that knows how to
serialize a status, and it get used everywhere."):
`SerializeStatus`/`ParseStatus` over a testonly protobuf message (code, message
bytes, payloads), used everywhere a Status crosses a process boundary.
`SerializeStatus` lands with 25.34 in `dcfs/testonly/status_wire`.
Never rebuild a Status from its parts (`ErrnoToStatus` over a carried message
doubles the strerror suffix). `status_dropped` reports
a failure branch (`if (!s.ok()) return false;`) that never mentions the status;
a new one fails `//tools:style_checks_test`, and the ones of the day it was
switched on are in `tools/style_checks_allow.txt`.

**Return a failed status or log it, never both** (1.7).
