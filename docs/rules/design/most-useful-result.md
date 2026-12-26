---
id: rule-most-useful-result
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: most-useful-result
order: 10
layout: bullet
title: Most useful result
index: code
index_order: 30
index_text: Where the contract allows several answers, give the most useful one (russ, 2026-10-17: "When there's ambiguity, you should be choosing the most _useful_ result.").
---

When an interrupted read has a partial result, dcfs must return the partial
result.

<!-- background -->

**Where the contract allows more than one answer, give the most useful
one.** russ, 2026-10-17: "When there's ambiguity, you should be choosing
the most _useful_ result." A readdir interrupted after it has built
some entries replies them as a short listing (a valid getdents result;
the next call continues) rather than EINTR, which would discard them. (A
short batch is not the "partial answer" ruled out above: getdents
returns listings in batches, a short batch is a valid result, and
entries added or removed during the listing may or may not appear, as on
the backing.) A read interrupted after some bytes returns them. The same
test applies to any choice the backing's contract leaves open.
