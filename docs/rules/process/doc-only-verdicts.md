---
id: rule-doc-only-verdicts
kind: local
mechanized: none
audience: [author, orchestrator, correctness, style-review, rules]
strength: rule
section: reviewed-slices
order: 20
layout: block
title: Verdicts that carry over doc-only commits
index: process
index_order: 102
index_text: A correctness MERGE carries over commits that change only Markdown that no tool, test or agent reads or a plan row's what column (russ, 2026-12-02: "Ok to verdicts carrying across commits that touch only documentation"; row F1328), and such a commit that applies the style seat's supplied replacement text verbatim counts as that seat's MERGE (russ, 2026-12-02: "Ok to your proposed changes to remove bottlenecks"; row F1329); land is to check both, and until rows F1328 and F1329 are done no correctness verdict carries and a FIXES-APPLIED delta read checks the supplied text (Main's rulings of 2026-12-02).
---

**Verdicts carry over doc-only commits** (russ, 2026-12-02, relayed by
Main: "Ok to verdicts carrying across commits that touch only
documentation", row F1328; and russ, 2026-12-02, relayed by the Concierge,
to the Concierge's proposal "Reviewer-supplied text ends the round. When
the only open findings are wording in documentation and the seat gives the
replacement text, applying it verbatim would need no further round, only a
diff check that the text matches": "Ok to your proposed changes to remove
bottlenecks", row F1329). Why (the Concierge's account, 2026-12-02, row
F1329): review rounds per change are the bottleneck, and each round that
only fixes the wording of a document, after the correctness seat has said
its substance holds, costs every seat again. That both are one rule, in
two clauses, is Main's ruling of 2026-12-02 (row F1329).

A doc-only commit changes only Markdown files (`*.md`) that no tool, test
or agent reads as input: none under `docs/rules/`, `.claude/` or
`.opencode/`, no `AGENTS.md`, `CLAUDE.md` or `OPENCODE.md` in any
directory, none under `docs/plan/efforts/` (whose `AGENTS.md` and
`README.md` files `tools/agents/live_briefs.py:collect` reads by
directory, whose `AGENTS.md` files are foremen's standing instructions,
and where that tool writes the briefs), none in a `testdata`
directory or named by a `BUILD.bazel` file, none whose path a file under
`tools/` names (such as `docs/coverage.md`, which
`tools/diff_coverage/diff_coverage_run.py` reads), and none a file
`tools/rules_gen.py` writes. A change under `docs/rules/` may be a rule
change, which keeps the rules seat; the others are inputs to code or to
agents, which the correctness seat judges (the author's reading, Church's,
2026-12-02, of russ's "touch only documentation" beside his "Docs are code
for agents" of 2026-11-05). A comment or a docstring is in a code file,
so a commit that changes one is not doc-only (Main's reading, 2026-12-02,
row F1328). It may also change the wording of existing plan rows,
`docs/plan/followups/*.tsv` and no other `.tsv` file, in the `what`
column (`tools/agents/followups.py:COLUMNS`), which tools only display,
save a leading `russ asks (YYYY-MM-DD HH:MM): ` prefix, which
`tools/agents/dashboard.py:QUESTION_WHAT` parses: the commit neither
adds, removes nor changes that prefix. A change to any other column (the
id, date, owner, trigger and status, which the tools read), or a row
added or removed, is behaviour, and the verdict does not
carry (Main's ruling, 2026-12-02, row F1329, at the Concierge's request;
the columns are the author's reading of the code, Church's, 2026-12-02).

- **The correctness verdict carries.** A MERGE of the correctness seat
  (`dcfs-reviewer`) recorded on a tree carries to the tip when every
  commit after that tree is doc-only (Main's reading, 2026-12-02, row
  F1328). The style seat's verdict is still on the tip itself, since
  documentation is what that seat reviews, save by the next clause.
- **Supplied text counts as the style seat's MERGE.** When the style
  seat's open findings are all wording in doc-only files and each gives
  its complete replacement text, the old text and the new (a direction
  does not qualify), a doc-only commit that applies them verbatim counts
  as that seat's MERGE with no new round, given a mechanical check that
  the text the commit adds equals the text the seat supplied (Main's
  ruling, 2026-12-02, row F1329). The commit holds only the supplied
  replacements, one commit for every seat's texts of the round, so the
  check has one diff to compare (the Concierge's request, row F1329). An
  author who declines a supplied text, or two seats that supply different
  texts for the same lines, leave an ordinary round (the Concierge's
  reading, 2026-12-02, row F1329).

`tools/agents:land` is to print each verdict it carried, the tree it was
recorded on and the paths changed since. Hopper builds both checks in land
and `tools/agents/review_verdict.py` (rows F1328 and F1329). Until rows
F1328 and F1329 are done, `tools/agents:land` carries no verdict this way,
and the supplied-text clause is met by the reviewer of record's
FIXES-APPLIED delta read
([reviewed slices](/docs/rules/process/reviewed-slices.md) 5a.3), which
confirms that the commit applies the supplied texts verbatim and nothing
else; land's check replaces that read (the Concierge's reading,
2026-12-02, row F1329, which Main accepted the same day). When land
checks a clause (row F1328 or F1329), the MERGE it carries, the
correctness seat's or the supplied-text one, joins the two carries
[review-seat scheduling](/docs/rules/process/review-seat-scheduling.md)
lists (a recorded rebase, a mechanical carry) and is an exception to
[reviewed
slices](/docs/rules/process/reviewed-slices.md) 5a.3's "any other change
needs another round" and to [step
review](/docs/rules/process/step-review.md)'s verdict on the final tree;
until then those rules stand as written.
