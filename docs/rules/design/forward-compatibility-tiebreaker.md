---
id: rule-forward-compatibility-tiebreaker
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: general-design
order: 20
layout: block
title: Forward compatibility is a tiebreaker
index: code
index_order: 306
index_text: Forward compatibility is a tiebreaker (russ, 2026-10-25).
---

Forward compatibility must not justify a cost. Forward compatibility may break
a tie.

<!-- background -->

Forward compatibility is a tiebreaker, never a reason on its own: it
never justifies extra code, an extra path or a meaningful cost.

Why: russ, 2026-10-25: "forwards compatibility is a very low priority, but
is nice-to-have." And, on the same change: "if Linux ever increases the max
stacking depth, by doing it this way we'll automatically start supporting
it."
