---
id: rule-no-conflict-files
kind: local
mechanized: none
audience: [author, correctness, orchestrator, rules]
strength: rule
section: docs-are-code
order: 30
layout: block
title: No file every change must edit
index: process
index_order: 101
index_text: No change introduces a file that independent changes routinely all edit (russ, 2026-11-20, relayed in Main 835: "I'd also like a rule and a mechanical heuristic that prevents us introducing such confict-files."; the rule is Main's text, to which russ answered "I agree"); the files that are already shared are split by the conflict-files redesign (Main 834).
---

russ, 2026-11-20, relayed in Main 835: "I'd also like a rule and a
mechanical heuristic that prevents us introducing such confict-files. Can
you propose some language for a rule?" Main proposed the text below, from
the headline to the end of the Why paragraph, and russ answered "I agree".

**No file every change must edit.** A reviewed branch stays valid while
main moves, so no file may be one that independent changes routinely all
edit.

- Per-item state lives one file per item, as rows (F853) and review
  findings already do: allowlists, ledgers, registries and ratchet entries.
- A derived file is never committed by a branch; land generates it on the
  merged tree.
- A total is computed, not stored: a count, a list of everything, or an
  index is derived from the per-item files.
- A document grows per subject (one file per tool or rule), not as one
  file every change to the area appends to.

When a change needs a new shared file, its author says why independent
changes won't routinely edit it, or splits it.

Why: a shared file turns unrelated changes into conflicting ones; each
conflict forces a rebase, which changes the patch and resets every review
on it. On 2026-11-20, tools/agents/README.md had been touched by 87 steps
in 14 days, and every rule branch regenerated the same seven documents.

How it applies today (Church's reading, row F1193, not russ's or Main's
words): russ asked for a rule against introducing such files, so a change
may neither add one nor turn a file into one. The files already shared are
split by the conflict-files redesign russ agreed to on 2026-11-20 (relayed
in Main 834: "I agree to all your recommendations for conflict-files
redesign."), whose rows Main 834 gives Hopper and Church:
`tools/agents/README.md` among them, and the generated rule documents. The
second bullet is that redesign's end state: until land generates those
documents on the merged tree, a branch commits `//tools:rules_gen`'s
output, and `tools/repo_shape.py` (`rule_indexes_stale`) checks it is
current. The figures in the Why are Main's, as Main 834 gives them.

The mechanical heuristics are Hopper's (Main 835, quoted in row F1193); until
they land `mechanized:` stays `none`, and the reviewer checklist asks the
question ([reviewer](/docs/rules/checklist-reviewer.md)).
