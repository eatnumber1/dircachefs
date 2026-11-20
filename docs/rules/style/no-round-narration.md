---
id: rule-no-round-narration
kind: local
mechanized: none
audience: [author, style-review, fact-check]
strength: rule
section: 7
order: 70
layout: bullet
title: No review-round narration
slice: [evidence]
index: style
index_order: 695
index_text: Commit bodies, plan notes, rows and rule files do not narrate review rounds; their history lives in the review records (russ, 2026-11-20: "Neither"; Main's statement of the ruling and its scope, row F1161).
---

**Commit bodies, plan notes, rows and rule files do not narrate review
rounds.** Asked on 2026-11-20 "May plan notes and commit bodies narrate
review rounds?", russ answered: "Neither". In Main's statement of the
ruling (row F1161): a commit body says what the change is and why, with
its evidence; a note states what is true and what was measured. The
history of the review rounds ("round 3 found X, round 4 fixed Y") lives in
the review records, the findings files under `docs/plan/review-findings/`
and the recorded verdicts (`tools/agents/README.md`, "review_verdict"), not
in the text. Main's statement also says what may stay: a fact that a
measurement was retaken, with the commit it was retaken at.

This rule's own reading, not Main's: a retaken measurement is evidence
about the measurement, and a round's story is not. So a change a review
asked for is described like any other change, by what it changes and why
("the bound's condition is per arm"), not by the round that asked for it.

Why: a narrative of rounds repeats what the review records already hold,
each finding and its verdict, and goes stale as rounds pass, while what a
change is and why it was made stays true of the change.

The scope, in Main's reading (2026-11-20, row F1161): the rule covers
commit bodies, the notes under `docs/plan/notes/`, a phase file's "As
built" notes, the rows under `docs/plan/followups/` and the rule files. It
does not cover `docs/plan/log.md`, the record of what happened, whose job
is to narrate events; a note whose subject is the review process itself;
or the review records. Where a request or a ruling came from may still be
said in a row's source column ("raised by the style seat on F1155"): that
is provenance, not a narrative of rounds. This rule's own reading, from
the rules review of F1161 and not Main's: a rule file's attribution may
name the review the same way ("from the 25.34 style review"); it names the
review by its step and reviewer, whose record holds the rest, and does not
retell what each round found. Text written before the rule stays until it
is next edited.

No check enforces the whole rule, because no pattern tells narration from
fact: narration takes many forms ("round 3 found", "Opus suggested", "after
review"), "round" has other meanings (a round trip, round-robin), and
whether a sentence is a retaken measurement turns on what it says, not on
its words. Row F1168 queues a narrow gate for the commonest form, "round"
followed by a number: once it lands, `.github/ci/commit_subjects.sh` will
refuse it in new commit bodies and `tools/repo_shape.py` in the files in
scope, with the files that match (about 70 on 2026-11-20) in a counted,
shrinking waiver list like `tools/repo_shape_first_person.txt`. The gate
will cover one form and reviewers the rest, so the rule stays
`mechanized: none` after it lands.
