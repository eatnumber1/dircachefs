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
index_text: An error is worse for a caller than a cache miss: serve the backing's answer uncached and log a warning (russ, 2026-11-17).
---

**An error is worse for a caller than a cache miss.** When dcfs cannot
cache what the backing filesystem reported (a value it cannot store, or a
refresh it cannot record), it serves the backing's answer uncached: it
commits nothing, gives an attribute timeout of 0 and logs a warning. It
fails a request only where the backing failed it, or where dcfs has no
correct answer to give. russ, 2026-11-17, ruling on one such case: "Log a
warning and return the raw value uncached", and then: "I'd like to
generalize that ruling I just made into something that can get added to
our philosophy rules. The reason I ruled that way is because errors are
more harmful to callers than non-caching."
