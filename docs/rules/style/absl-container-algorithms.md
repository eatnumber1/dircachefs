---
id: rule-absl-container-algorithms
kind: local
mechanized: style_matcher:iterator_pair_algorithm
audience: [author, style-review]
strength: rule
section: 1.2
order: 120
layout: bullet
title: Abseil container algorithms
index: style
index_order: 200
index_with: std-optional-string-view
index_label: container algorithms (russ, 2026-10-10)
---

Use Abseil's container algorithms on a range (`absl::c_copy(in, out)`), not a
`std::` algorithm on an iterator pair
(`std::copy(in.begin(), in.end(), out)`); applies to tests too.

<!-- background -->

**Abseil's container algorithms, not iterator pairs** (russ, 2026-10-10,
on `std::copy(in.begin(), in.end(), buf.begin())` in `backing.cc`:
"There are helper functions in absl/algorithm/container.h that let you
do e.g. `absl::c_copy(in, buf.begin());`. Use those instead of functions
like std::copy."). `absl::c_copy`, `absl::c_sort`, `absl::c_find`,
`absl::c_any_of`, `absl::c_count`, `absl::c_equal` and the rest of
`absl/algorithm/container.h` (`@absl//absl/algorithm:container`) take
the range; `std::copy(x.begin(), x.end(), ...)` says the same thing
twice and lets the two ends disagree. A `std::` algorithm is written
only where no `absl::c_` form exists (a sub-range on purpose, which the
comment then names, or an algorithm Abseil does not wrap), and
`std::begin`/`std::end` only to build such a sub-range. Applies to
tests too. Mechanically: `tools/style_matchers/iterator_pair_algorithm.query`
(25.21) reports a `std::` call whose first two arguments are `begin()` and
`end()` (or `std::begin`/`std::end`) of one variable or member, in
`dcfs/`, `bench/` and `tools/`; the sites that existed are in the
shrinking `tools/style_checks_allow.txt`.
