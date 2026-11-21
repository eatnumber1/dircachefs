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
the headline to the end of the Why paragraph, and russ answered "I agree";
Main corrected the Why's figures on 2026-11-20 (row F1193).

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
on it. On 2026-11-20, tools/agents/README.md had been touched by commits
of 87 distinct steps in 14 days (Main's count, 2026-11-20), and every rule
branch regenerated its topic's guide page and index, the authors' guide
and one reviewer index per audience.

How it applies today (Church's reading, row F1193, not russ's or Main's
words): russ asked for a rule against introducing such files, so a change
may neither add one nor turn a file into one. The author says why in the
commit that adds the file; for a list-shaped `.txt` or `.tsv` under
`tools/` or `docs/`, row F1196's check 3 will read it. The files already
shared are split by the conflict-files redesign russ agreed to on
2026-11-20 (relayed in Main 834: "I agree to all your recommendations for
conflict-files redesign."), whose items Main 834 gives Hopper and Church
(items 1 and 4 are quoted in row F1193): `tools/agents/README.md` among
them, the generated rule documents and the append-only allowlists and
ratchets.

(Church's reading, row F1193, not russ's or Main's words:) For review
findings the item is the review, for good: they are one file
per review, not per finding, as [track review
findings](/docs/rules/process/track-review-findings.md) has them (russ,
2026-11-13: "One file per finding will generate a TON of files").

(Church's reading, row F1193, not russ's or Main's words:) The bullets
are the redesign's end state, so until its rows land:

- the single files that live rules or checks have agents edit stay as they
  are, among them the allowlists, registries, ratchets, ledgers and tables
  (the `tools/repo_shape_*.txt` lists, `tools/gated_files.txt` with the
  files it gates, `dcfs/coverage_baseline.txt` and
  `docs/plan/deciding-grants.tsv`) and the shared documents
  (`tools/agents/README.md`, which `direct_invocation_test.py` checks for
  each script, `docs/plan/log.md` and the Limitations list of `README.md`,
  which `tools/repo_shape.py` checks with `disabled_checks_listed`), each
  under its own rule.
  Row F1195 (Hopper, Main 834's item 4) moves the lists it names to one
  file per entry; another moves when its own row says how, whether that
  row is for an item of the redesign Main 834 gives or for a file that
  row F1196's check finds to be a conflict file;
- a branch commits every derived file whose check requires it today,
  among them `//tools:rules_gen`'s output, which `tools/repo_shape.py`
  (`rule_indexes_stale`) checks, until land generates those documents on
  the merged tree (row F1194, Hopper, Main 834's item 1); and the
  `.clang-tidy` lines `//tools:approved_macros -- --write` writes, the
  `docs/rules/google/` stubs `//tools:google_stubs -- --write` writes,
  `MODULE.bazel.lock`, `third_party/debian/debs.lock` (checked by
  `//third_party/debian:version_check_test`) and
  `tools/embeddings/requirements_lock.txt` (checked by
  `//tools/embeddings:requirements_test`), which no row moves into land
  yet.
  (`dcfs/shipped_deps.txt` is not derived: it is a golden that a new
  shipped dependency edits on purpose.)

What a rule branch regenerates depends on the rule (`tools/rules_gen.py`,
`generate`): its topic's document where the topic has one (`GUIDES`),
the topic index its `index:` key names, the authors' guide when its
audience has author, a reviewer index for each reviewing audience when it
is not mechanized, `docs/rules/mechanized.md` when it is, and a slice page
for each slice it is in. A Google stub has no topic document and no
`index:` key, but it is in the authors' guide and the reviewer index of
each audience it has, which `//tools:google_stubs -- --write` rewrites
with it. The Why's list is Main's summary of the common case.

The mechanical heuristics are Hopper's, row F1196 (Main 835's checks 1 to
3); until they land `mechanized:` stays `none`, and the reviewer
checklist asks the question ([reviewer](/docs/rules/checklist-reviewer.md)).
