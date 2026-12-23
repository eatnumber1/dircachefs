---
id: rule-banned-std-names
kind: local
mechanized: style_matcher:banned_std
audience: [author, style-review]
strength: rule
section: 1.2
order: 90
layout: bullet
title: Banned std names
index: style
index_order: 740
index_with: pointer-nullability
index_note: (russ, 2026-10-10)
---

No `std::function`, `std::unordered_*` or `std::chrono`; use Abseil's:
`flat_hash_map`/`set`, with `std::unique_ptr<V>` values if they must keep
their address, `node_hash_*` only if keys must too.

<!-- background -->

Which table when: Abseil's container guide (russ, 2026-12-22: "follow Abseil's rule, not what I said"), https://abseil.io/docs/cpp/guides/container.

**Banned: `std::function`, `std::unordered_map`/`std::unordered_set`,
`std::chrono`** (russ, 2026-10-10: "These classes / functions are
banned. Abseil's versions are always better."). In their place:
`absl::AnyInvocable` (owning) or `absl::FunctionRef` (a parameter that
is only called); `absl::flat_hash_map`/`flat_hash_set`
(`node_hash_*` when pointers into the table must stay valid);
`absl::Time`/`absl::Duration`/`absl::Now()` for time arithmetic (never
for waiting: 1.11). Everywhere, tests included. Mechanically:
`tools/style_matchers/banned_std.query` (25.21) reports every use of the
three names in `dcfs/`, `bench/` and `tools/`; the sites that existed are
in the shrinking `tools/style_checks_allow.txt`.
