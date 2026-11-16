---
id: rule-model-choice
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: model-choice
order: 10
layout: bullet
title: Model choice
index: process
index_order: 695
index_text: Model choice: the cheapest model and effort level that pass the screen; nothing above medium effort until a screen warrants it (russ, 2026-11-16: "Any models that are set to 'high' effort and have not completed our modern screens indicating that 'high' is warranted, have Knuth them to medium effort."), which by Main's reading bounds dispatched jobs and leaves a session's own effort to russ; Gemini 4 Hydrogen may take Flash's seats until its screen finishes (russ, 2026-11-16: "Any chains which currently use Flash can use Hydrogen instead (as a provisional exception), and the provisional ends when Hydrogen's screening is finished."); a doubt about a screen's result goes into fixing the screen (corpus, decoys, scoring), not into picking a stronger model by judgement (russ, 2026-10-26: "If we trust our screening process, then we should use the cheapest model that passes the screen. If we don't trust the screening process, then we need to improve the screening process.").
---

**Use the cheapest model that passes the screen** (russ, 2026-10-26: "If we
trust our screening process, then we should use the cheapest model that passes
the screen. If we don't trust the screening process, then we need to improve
the screening process."). Context: Main had picked agy/gemini-4-argon-high as
a deciding-reviewer candidate by copying the researcher chain's effort level,
and proposed skipping low effort without measuring it. Consequences: every
model and effort level is screened; a chain uses the cheapest entry that
passes; a doubt about a screen's result goes into fixing the screen (corpus,
decoys, scoring), not into picking a stronger model by judgement.

**No job runs above medium effort until a screen warrants it** (russ,
2026-11-16: "Any models that are set to 'high' effort and have not completed
our modern screens indicating that 'high' is warranted, have Knuth them to
medium effort. Make sure Knuth screens at lowest effort first, then moves
upwards. Again, 'cheapest first'."). Main's reading, 2026-11-16, not russ's
words: per model and role; a level up only after the lower level fails; the
cap bounds dispatched jobs (a chain entry, an agent type's `effort:`, or an
effort passed by hand). A session's own effort stays russ's to set: the
orchestrator's by rule 6 of "Using Gemini through `agy`" in
`docs/plan/process.md` ("The orchestrator's own effort is the session's,
which russ sets"), a foreman's by Main's reading. Knuth's reading,
2026-11-16 (F1012 review r1), not russ's or Main's words: a screen warrants
an effort above medium for a model in a role when that role's screen has
scored the model failing at the next lower effort and passing at this one.
For dcfs-reviewer, failing means `docs/plan/slice-screen.tsv` holds a row
for that chain entry whose status is not `deciding`, and passing means its
row for every slice is `deciding` (as one review bar asks); the first
`slice_score --write` creates that table. For every other role, failing and
passing are that role's own screen's result
(`docs/plan/notes/screens-all-roles-2026-11-14.md` lists each). The
screen's run at the higher effort is the one job allowed above medium
before it passes. A role with no screen yet stays at medium.

**Gemini 4 Hydrogen may take Flash's seats until its screen finishes**
(russ, 2026-11-16: "Gemini 4 Hydrogen is analogous to Gemini Flash, but is
more recent and so likely is better at the same token cost. Any chains
which currently use Flash can use Hydrogen instead (as a provisional
exception), and the provisional ends when Hydrogen's screening is
finished."). It is an exception to the cheapest-pass rule above, for
Flash's seats only, reading and writing alike. Knuth's reading,
2026-11-16, not russ's words: when Hydrogen's screen for a seat finishes,
the seat keeps Hydrogen at the lowest effort that passed; if Hydrogen
passed at no effort the cap allows, the seat goes to the chain's cheapest
entry that has passed that screen at an effort the cap allows (Flash only
on those terms: its passes so far were measured at high); a seat whose
role has no screen (or no runner) yet keeps Hydrogen until that screen
exists and Hydrogen has run it.
`docs/plan/followups/F1016.tsv` tracks the screens.

The cheapest-pass rule refines
[chain free local fit](/docs/rules/orchestrator/chain-free-local-fit.md):
that rule orders the models that fit by cost, and this one makes the screen
the test of fit, so a doubt about the screen is fixed in the screen (corpus,
decoys, scoring), never by picking a stronger model by judgement. The
screen's bar is based on the job, not the worker
([bar is the job](/docs/rules/process/bar-is-the-job.md)).
