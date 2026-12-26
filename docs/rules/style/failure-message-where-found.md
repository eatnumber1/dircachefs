---
id: rule-failure-message-where-found
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.6a
order: 30
layout: bullet
title: Write the failure message where it is found
index: style
index_order: 780
index_with: do-thing-handle-return
index_note: (russ, 2026-10-11)
---

The error handling of a call must log the failure of the call. A later branch
must not explain an earlier failure.

<!-- background -->

**The message about a failure is written where the failure is found,
even when the function carries on** (russ, 2026-10-11, on
`RaiseFileLimit`'s `if (second.ok()) { LOG(WARNING) ... } else { LOG ...
}`: "why are we logging a warning if the status we just checked is ok?
I had to read further up in the function to understand. You should be
doing the logging of the warning in the if statement above it which
currently is just `if (first.ok()) return;` as since it's the error
handling line following the setrlimit call, it's logically 'attached'
to it."). The handling of a failure, a return or a log line or a
fallback, sits in the `if` right after the call; a later branch never
explains an earlier failure. So: `setrlimit(want)`; `if (!ok) { LOG the
nr_open refusal; fall through to the hard-limit attempt }`;
`setrlimit(hard)`; `if (!ok) { LOG that too; return; }`.
