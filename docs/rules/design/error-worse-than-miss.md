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
index_text: An error is worse for a caller than a cache miss: what dcfs cannot cache it serves uncached, with a warning; it fails a request only where the backing failed it, where success would let the cache later serve something wrong, or where it has no correct answer to give, such as ESTALE or EINTR (russ, 2026-11-17: "errors are more harmful to callers than non-caching."; and on FSYNC: "failing an fsync if dcfs's cache fails to become durable is the correct choice.").
---

**An error is worse for a caller than a cache miss.** russ, 2026-11-17, ruling
on one such case (a backing `statx` time whose nanoseconds are 1e9 or more,
which dcfs cannot cache; Brooks's message 574): "Log a warning and return the
raw value uncached", and then: "I'd like to generalize that ruling I just made
into something that can get added to our philosophy rules. The reason I ruled
that way is because errors are more harmful to callers than non-caching."

russ, 2026-11-17, on whether a failed durable point should still fail an
`FSYNC`: "Shallowly, an fsync that reports success after dcfs's cache
failed to become durable would be acceptable because that maintains the
"behave like the backing" property. However a failed cache fsync means
that a power loss or other later access can serve incorrect stale data
from the cache, which breaks our correctness property. So failing an fsync
if dcfs's cache fails to become durable is the correct choice."

(Church's reading, 2026-11-17, not russ's words:)
- When dcfs cannot cache what the backing filesystem reported (a value it
  cannot store, or a refresh it cannot record), it serves the backing's
  answer uncached: it commits nothing of what it could not cache, sets every
  cache timeout its reply carries to 0 (the attribute timeout, and on an entry
  reply the entry timeout too), and logs a WARNING, at most one such
  warning per minute for the whole daemon (one limit shared by every case).
- dcfs fails a request only where the backing failed it, where answering
  success would let the cache later serve something wrong, or where dcfs
  has no correct answer to give. A failed durable point is the second
  kind, so it still fails an `FSYNC` or `FSYNCDIR` with `EIO`
  ([sync points](/docs/rules/design/sync-points.md)). A handle whose row
  is gone gets `ESTALE`
  ([identity match](/docs/rules/design/identity-match.md)), and a request
  dcfs stopped gets `EINTR`
  ([cancellation](/docs/rules/design/design-cancellation.md)): the third
  kind.
