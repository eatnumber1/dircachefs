---
id: rule-new-guest-script-thin-glue
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 4
order: 100
layout: bullet
title: A new guest script is thin glue
index: tests
index_order: 50
index_text: No new shell for guest tests (from step 25.34): a new guest test is a `qemu_cc_test`, and a new guest script is thin glue (orchestrator ruling, 2026-10-18).
---

**A new guest script is thin glue** (orchestrator ruling, 2026-10-18, from
the 17.6 style review): it sources `lib.sh`, uses its helpers, defines no
functions and ends by running one C++ binary. Until 25.34's helpers land,
that binary may go in the shared initramfs; afterwards it moves to its own
`qemu_cc_test`.
