---
id: rule-test-strings-by-fields
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 100
layout: bullet
title: Test a debug string by its fields
index: tests
index_order: 280
index_with: test-against-minimum-kernel
---

A test of a log string must check each important field. A test of a log
string must not check the whole log string.

<!-- background -->

**A debug or log string is tested for its important fields, never
against a hard-coded whole.** One substring (or regex) per field the
reader of the string depends on: for a file handle's `ToString`, the
filesystem uuid, the subvolume, the handle type and the handle bytes; for
a node's, the node id, the generation and the handle length. Neither the
separators between them nor the order is part of the contract, so a
reformatting that keeps every field does not break the test, and a field
that goes missing does (`FileHandleValueTest.ToStringHasEveryField`). A
string that is a format other code parses (a wire or database key) is a
different thing, and its exact bytes are tested.
