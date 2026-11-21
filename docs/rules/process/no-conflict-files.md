---
id: rule-no-conflict-files
kind: local
mechanized: none
audience: [author, correctness, orchestrator]
strength: rule
section: docs-are-code
order: 30
layout: block
title: No file every change must edit
index: process
index_order: 101
index_text: No file may be one that independent changes routinely all edit, so a reviewed branch stays valid while main moves (russ, 2026-11-20, relayed in Main 835: "I'd also like a rule and a mechanical heuristic that prevents us introducing such confict-files."; the text is Main's, which russ approved).
---

**No file every change must edit.** A reviewed branch stays valid while
main moves, so no file may be one that independent changes routinely all
edit (russ, 2026-11-20, relayed in Main 835: "I'd also like a rule and a
mechanical heuristic that prevents us introducing such confict-files. Can
you propose some language for a rule?"; and, on Main's text below: "I
agree").

- State kept per item is one file per item, as rows are (F853): review
  findings, allowlists, ledgers, registries and ratchet entries included.
- A derived file is never committed by a branch: land generates it on the
  merged tree.
- A total is computed, not stored.
- A document grows per subject.

When a change needs a new shared file, its author says why independent
changes won't routinely edit it, or splits it.

Why (Main, 2026-11-20): a shared file turns unrelated changes into
conflicting ones; each conflict forces a rebase, which changes the patch
and resets every review on it. On 2026-11-20, `tools/agents/README.md` had
been touched by 87 steps in 14 days, and every rule branch regenerated the
same seven documents.

The mechanical heuristics are Hopper's checks, not yet built (row F1193
names them); until they land `mechanized:` stays `none`, and the reviewer
checklist asks the question ([reviewer](/docs/rules/checklist-reviewer.md)).
