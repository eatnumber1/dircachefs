---
id: rule-undocumented-kernel-behaviour
kind: local
mechanized: none
audience: [author, protocol, correctness]
strength: rule
section: undocumented-kernel-behaviour
order: 10
layout: bullet
title: Undocumented kernel behaviour only when nothing else serves
index: code
index_order: 65
index_text: A design relies on kernel behaviour no documented API promises only when no documented API gives the feature, no redesign avoids it without costing another requirement, and kernel facts tests pin it (russ, 2026-11-30).
---

- **Undocumented kernel behaviour only when nothing else serves** (russ,
  2026-11-30, to Brooks in the 24.8 and F1287 discussion: "As a general
  rule, it's ok to rely on kernel facts (1) only when no documented API is
  available for that feature, (2) there's no redesign available to us that
  avoids the undocumented feature (or alternatively no redesign available
  that doesn't compromise on other requirements such as not adding
  additional I/O), and (3) robust kernel facts tests get built."). A kernel
  fact here is a behaviour of the kernel that no documented API promises,
  such as ext4 committing the whole journal on a directory's fsync, or which
  descriptor receives a one-time `EIO`. A design that relies on one says in
  the design text, where it relies on it, why each of the three holds: the
  documented API it looked for, the redesign it weighed and the requirement
  that redesign would cost, and the `kernel_facts_test` case that pins the
  behaviour ([kernel invariants are
  pinned](/docs/rules/style/kernel-invariants-pinned.md)), cited as [the
  kernel citation form](/docs/rules/style/kernel-citation-form.md) says.
  A check that each such citation names its test is row F1291.
