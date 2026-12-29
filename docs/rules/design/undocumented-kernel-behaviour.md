---
id: rule-undocumented-kernel-behaviour
kind: local
mechanized: none
audience: [author, protocol, correctness]
strength: rule
waits_for: [F1291, F1297]
section: undocumented-kernel-behaviour
order: 10
layout: bullet
title: Undocumented kernel behaviour only when nothing else serves
index: code
index_order: 65
index_text: A design relies on kernel facts only when no documented API gives the feature, no redesign avoids it without costing another requirement, and robust kernel facts tests are built (russ, 2026-11-30).
---

When a documented API serves, dcfs must not depend on undocumented kernel
behaviour. When a redesign serves, dcfs must not depend on undocumented
kernel behaviour. When dcfs depends on undocumented kernel behaviour, the
design must state the reason. When dcfs depends on undocumented kernel
behaviour, a test must pin the kernel fact.

<!-- background -->

**Undocumented kernel behaviour only when nothing else serves** (russ,
2026-11-30, in the step 24.8 discussion: "As a general rule,
it's ok to rely on kernel facts (1) only when no documented API is
available for that feature, (2) there's no redesign available to us that
avoids the undocumented feature (or alternatively no redesign available
that doesn't compromise on other requirements such as not adding
additional I/O), and (3) robust kernel facts tests get built.").

How to apply (a reading, 2026-11-30, not russ's words): a kernel fact here is a
behaviour of the kernel that no documented API promises, such as ext4 committing
the whole journal on a directory's fsync, or which descriptor receives a
one-time `EIO`. A paragraph of `docs/design.md`, or of a step's design note
under `docs/plan/notes/`, that relies on one links this rule and says why each
of the three holds: the documented API it looked for, the redesigns it weighed,
if any, and the requirement each would cost, and the case that pins the
behaviour, named as `test/qemu/guest/kernel_facts_test.cc:CASE` ([kernel
invariants are pinned](/docs/rules/style/kernel-invariants-pinned.md); the case
cites the kernel as [how to cite the
kernel](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/style/kernel-citation-form.md)
says). The check that each such paragraph names a case that exists is row F1291.
Paragraphs that relied on one before this rule, such as the sync point's fsync
of a source's root ("Sync points", `docs/design.md`), are brought under it by
row F1297, which lists each and adds its link, its reasons and its case.
