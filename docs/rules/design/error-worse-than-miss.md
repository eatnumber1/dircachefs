---
id: rule-error-worse-than-miss
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: most-useful-result
order: 20
layout: bullet
title: An error is worse than a cache miss
index: code
index_order: 35
index_text: An error is worse for a caller than a cache miss: what dcfs cannot cache it serves uncached, with a warning (russ, 2026-11-17: "errors are more harmful to callers than non-caching.").
---

**An error is worse for a caller than a cache miss.** russ, 2026-11-17,
ruling on one such case: "Log a warning and return the raw value
uncached", and then: "I'd like to generalize that ruling I just made into
something that can get added to our philosophy rules. The reason I ruled
that way is because errors are more harmful to callers than non-caching."

(Church's reading, 2026-11-17, not russ's words:)
- When dcfs cannot cache what the backing filesystem reported (a value it
  cannot store, or a refresh it cannot record), it serves the backing's
  answer uncached: it commits nothing of what it could not cache, timeout 0
  wherever the reply carries one (the attribute timeout, and on an entry
  reply the entry timeout too), and logs a WARNING, at most one per minute
  for the daemon.
- In that case it fails the request only where the backing failed it, or
  where dcfs has no correct answer to give.
- The rule covers what dcfs could not cache. A durable point that fails
  still fails an `FSYNC` or `FSYNCDIR` with `EIO`
  ([sync points](/docs/design.md#sync-points)); whether that should change
  is row F1061, for russ.
