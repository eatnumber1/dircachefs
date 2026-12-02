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
index_text: A correctness MERGE carries over commits that change only Markdown outside the rules or a plan row's what column (russ, 2026-12-02: "Ok to verdicts carrying across commits that touch only documentation"; row F1328), and such a commit that applies the style seat's supplied replacement text verbatim counts as that seat's MERGE (russ, 2026-12-02: "Ok to your proposed changes to remove bottlenecks"; row F1329); land checks both (Main's rulings of 2026-12-02).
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

A doc-only commit changes only Markdown files (`*.md`), none of them a
rule file or a template under `docs/rules/` or a file `tools/rules_gen.py`
writes: those are rule changes, which keep the rules seat. A comment or a
docstring is in a code file, so a commit that changes one is not doc-only
(Main's reading, 2026-12-02, row F1328). It may also change the wording of
existing plan rows, `docs/plan/followups/*.tsv` and no other `.tsv` file,
in the one column no tool acts on: the `what` column
(`tools/agents/followups.py:COLUMNS`), save its leading `russ asks` marker,
which `tools/agents/dashboard.py:QUESTION_MARKER` reads. A change to any
other column (the id, date, owner, trigger and status, which the tools
read), or a row added or removed, is behaviour, and the verdict does not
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

`tools/agents:land` prints each verdict it carried, the tree it was
recorded on and the paths changed since. Hopper builds both checks in land
and `tools/agents/review_verdict.py` (rows F1328 and F1329). Until they
land, land carries no verdict this way, and the supplied-text clause is
met by the reviewer of record's FIXES-APPLIED delta read
([reviewed slices](/docs/rules/process/reviewed-slices.md) 5a.3), which
confirms that the commit applies the supplied texts verbatim and nothing
else; land's check replaces that read (the Concierge's reading,
2026-12-02, row F1329, which Main accepted the same day).
