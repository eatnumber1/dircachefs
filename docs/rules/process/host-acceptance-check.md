---
id: rule-host-acceptance-check
kind: local
mechanized: none
audience: [author, correctness, orchestrator]
strength: rule
section: host-acceptance-check
order: 50
layout: block
title: Host acceptance checks for properties only the maintainer's host has
index: process
index_order: 790
index_text: A property that exists only on the maintainer's host (kernel policy, devices, real caches) is checked by an unprivileged, opt-in host acceptance check that is triggered by changes to its inputs and records the commit and result; everything else stays in QEMU guests (russ, 2026-10-28: "Yes, this is ok with me to run the host acceptance check on the machine. Can we frame this as a general rule and not a one-off exception?").
---

Only a host-only property may have a host acceptance check. A host acceptance
check must not need a privilege. A host acceptance check must not run in CI. A
host acceptance check must name the inputs of the check. A host acceptance
check must record the commit and the result. A host acceptance check must not
write outside the scratch directory.

<!-- background -->

**A property that exists only on the maintainer's host (its kernel policy, its
devices, its real caches) is checked there, by a host acceptance check. Every
other property stays in QEMU guests.** The "tests run in QEMU guests" rule
(AGENTS.md) keeps its force for everything else.

A host acceptance check:

- is unprivileged, and writes only its own scratch directory;
- is opt-in: it is not in `tools/bazel test //...` and not in CI;
- is triggered by changes to the inputs it checks, and says which inputs
  those are;
- records the commit it ran on and its result, in a file the merge record cites.

Why: russ asked for this as a general rule, not a one-off exception, on
2026-10-28, when the Debian lane rootfs slice 2 needed a host check for a
property no guest can show. russ agreed with the rule adjustments on
2026-10-29.

How to apply: before a check is written for the host, name the host-only
property. If a guest or a host-static test can show it, use that instead.
