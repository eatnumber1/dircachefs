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

No `std::function`, `std::unordered_*`, `std::map`/`set`, `std::bind`,
`std::to_string`, `std::sto*` or `std::chrono`; the finding names each
Abseil replacement.

<!-- background -->

Which table when: Abseil's container guide (russ, 2026-12-22: "follow Abseil's rule, not what I said"), https://abseil.io/docs/cpp/guides/container.

**Banned: `std::function`, `std::unordered_map`/`std::unordered_set`,
`std::chrono`** (russ, 2026-10-10: "These classes / functions are
banned. Abseil's versions are always better."). Added 2026-12-22:
`std::map`, `std::set` and their multi forms, `std::bind`,
`std::to_string` and the `std::sto*` parses. Asked whether to ban the
kind of `std::unordered_map` and `std::map` too, russ said: "No, we can
ban them for all code. Removing them should likely be straightforward."
So no allowlist and no exemption. Why: Abseil's container guide calls
`btree_map`/`btree_set` "more efficient replacements for `std::map` and
`std::set` in most cases"; `std::stoi` and its family report bad input
by throwing and we build with `-fno-exceptions`, so bad input would
crash; `std::to_string` is `absl::StrCat`; `std::bind` is a lambda (or
`absl::bind_front`). In their place:
`absl::AnyInvocable` (owning) or `absl::FunctionRef` (a parameter that
is only called); `absl::flat_hash_map`/`flat_hash_set`, unless order is needed:
`absl::btree_map`/`btree_set` (which, like the flat tables, move their
elements on insert and erase; `btree_map<K, std::unique_ptr<V>>` when
an address must live, `node_hash_*` only if the keys must keep theirs
too); `absl::StrCat` for `std::to_string`; `absl::SimpleAtoi` or
`SimpleAtod` for `std::sto*`, which differ from the C parses in a sign,
trailing text and overflow (blanks around the number are skipped, but a
split on spaces before it is another trap: the tab in "VmRSS:<tab>7180 kB"
became a field of its own, 2026-12-22); a lambda or
`absl::bind_front` for `std::bind`;
`absl::Time`/`absl::Duration`/`absl::Now()` for time arithmetic (never
for waiting: 1.11). Everywhere, tests included. Mechanically:
`tools/style_matchers/banned_std.query` (25.21) reports every spelling of
a banned type or name in `dcfs/`, `bench/`, `tools/`, `test/qemu` and our
`third_party/` code, with no allowlist lines. A use through a `using`
alias or `auto` is not a second spelling: the line that names the type
is the report.
