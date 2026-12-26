---
id: rule-pay-on-the-rare-day
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: behave-like-backing
order: 20
layout: block
title: Pay on the rare day, not on the normal day
index: code
index_order: 12
index_text: Pay on the rare day, not on the normal day: what a file is comes first, then no spin-up in daily use, then how a file was used after the cache is lost (russ, 2026-12-25).
---

A correct answer must come before a saved spin-up. dcfs must not add a spin-up
to normal operation. After a loss of the cache, dcfs may lose a usage fact.
`docs/limitations.md` must state each lost usage fact. Before dcfs loses a new
usage fact, russ must approve the loss.

<!-- background -->

**Pay on the rare day, not on the normal day.** Where goals conflict, this is
the order:

1. **Never wrong about what a file is, or whether it is safe.** Its contents,
   name, size, owner and permissions, which file a handle means, and whether
   what was written is on the disk. No spin-up saved is worth an error here,
   on a rare day either: an `fsync` that says OK after a failed write, because
   the cache that remembered the failure was deleted, is a defect.
2. **No spin-up in normal daily operation** that the backing filesystem alone
   would not need.
3. **How a file was used,** once the cache is lost. This may suffer if all of
   these hold:
   - it happens only when the cache is lost;
   - keeping it would cost spin-ups in daily use;
   - dcfs falls back to what the backing filesystem itself says;
   - `docs/limitations.md` says so.

While the cache is there, dcfs
[behaves like the backing](/docs/rules/design/behave-like-backing.md), and this
rule excuses nothing. Each new case under 3 goes to russ before it is built.

The one case so far: the access times that dcfs stamps for directories and
symlinks live only in its cache (row F3150). russ, 2026-12-25: "it's ok with me
because (1) cache loss should be rare, and (2) the alternative would involve
writing to the disk, which would spin it up in the course of normal daily
operation, and avoiding those "normal daily operation spinups" is more
important to me than atime inaccuracy in the case of cache loss (as long as we
document it)."

Cache loss is rare only if an upgrade is none: an update
[keeps the cache](/docs/rules/design/no-backcompat.md).
