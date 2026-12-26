---
id: rule-hash-table-choice
kind: local
mechanized: [style_matcher:kept_element_address, repo_shape:node_hash_without_reason]
audience: [author, style-review]
strength: rule
section: 1.2
order: 227
layout: bullet
title: Which hash table, and no kept address of a moving element
index: style
index_order: 238
index_with: std-optional-string-view
---

Code must not keep the address of an element of a `flat_hash_*` or a
`btree_*` table. Code should use `absl::flat_hash_map`. A `node_hash_*` table
must carry a comment on the stable key.

<!-- background -->

**Follow Abseil's container guide** (russ, 2026-12-22: "we should add a check
that makes agents use absl::node_hash_map if pointer stability is required",
then: "No, follow Abseil's rule, not what I said."). The guide
(https://abseil.io/docs/cpp/guides/container, which
https://abseil.io/tips/136 names as the reference) says: "Use
absl::flat_hash_map most of the time"; "If pointer stability of values (but
not keys) is needed, use absl::flat_hash_map<Key, std::unique_ptr<Value>>";
"Use absl::node_hash_map or absl::node_hash_set when pointer stability of
both keys and values is required (rare)". Two checks:

- `tools/style_matchers/kept_element_address.query` reports the address of an
  element of an `absl::flat_hash_*` or `absl::btree_*` table that is kept:
  `&map[k]`, `&map.at(k)`, `&*it`, `&it->second` (or `std::addressof` of
  one) stored in a member or put in a member container, and a reference
  member bound to one. Not reported: returning such an address (a lookup
  function, whose caller uses it at once), and copying a pointer the table
  holds (`map<K, V*>`: the object lives elsewhere, whoever owns it). The
  message gives the guide's three cases in that order. Not seen: an address a
  caller keeps after a return, and one that goes stale within one function.
- `repo_shape:node_hash_without_reason` reports a use of `node_hash_map` or
  `node_hash_set` with no comment on its line, or in the comment block just
  above it, that mentions the key: the guide calls the case rare, and a use
  for the values alone is a `flat_hash_map<Key, std::unique_ptr<Value>>`.
