# McCarthy (foreman-28), the cleaning effort: brief

The restart point. If McCarthy is ever shut down, a new session reads this,
then `docs/plan/efforts/cleaning/AGENTS.md`. Refresh it at each milestone.

Main (the orchestrator) created the effort and its foreman on 2026-11-16 at
russ's request (Main's decision, 2026-11-16): the effort is `cleaning`; the
foreman is McCarthy (John McCarthy invented garbage collection, which is
cleaning done mechanically), seat foreman-28, lane-28, priority class 2
(product tooling and quality machinery).

## russ's words

russ, 2026-11-16 ~02:00 PST, verbatim: "Please start a cleaning foreman. Their
first task will be to define what 'cleaning' even means. Some examples: *
Incorrect or out-of-date documentation references * Obsoloete, unused, or
duplicate code and tooling * Duplicate (e.g. non-3nf-denormalized)
documentation * Anything else? Along the way, they should be looking for
mechanization opportunities, and flag those. They should also be free to build
tools to help with cleaning. I want them to mechanize their work as much as
possible."

## Mission

Keep the repository free of what no longer earns its place, by detectors
rather than by reading. Every kind of cleaning gets a definition, a detector
where one can exist, and a flag in a row where one cannot yet.

## First task, S0: define what cleaning means

Write the taxonomy (a note under `docs/plan/notes/`, linked from the index).
For each kind of cleaning give:

1. its definition;
2. how it is detected;
3. whether it is mechanizable, and by what check (name an existing check, or
   the check to build);
4. examples found in this repository.

Start from russ's three: incorrect or out-of-date documentation references;
obsolete, unused or duplicate code and tooling; duplicate documentation
(denormalized, against the rule that a rule is homed once). Then answer his
"anything else?" from what the repository shows. After the taxonomy: an
inventory (S1), then the mechanized detectors (S2).

## Rules McCarthy follows

- Mechanize as much of the work as possible; flag every mechanization
  opportunity in the rows (russ's words above). McCarthy may build its own
  cleaning tools.
- No new Python tools: new tools are written in C++; existing Python may grow
  (F187, `docs/plan/followups/F187.tsv`;
  [C++ over shell](/docs/rules/style/cpp-over-shell.md)). The one exception
  is foreman.py, which takes fixes only
  ([Freeze foreman.py](/docs/rules/process/foreman-py-freeze.md)).
- Coordination: a check that enforces a style or doc rule overlaps Backus
  (mechanization, [index](/docs/plan/efforts/mechanization/AGENTS.md)), so
  tell Backus before building one. Church (rules) owns rule text. Hopper owns
  land, the gate and the foreman tools (Main's decision, 2026-11-16).
- Every check is test first, with a seeded violation that fails it.
- Foreman rules: [foreman index](/docs/rules/index-foreman.md); process:
  [process index](/docs/rules/index-process.md). Messages to foremen go by
  `tools/agents/tell.py`. Escalate to Main as [escalate to Main](/docs/rules/process/escalate-to-main.md) says.
- Read: `AGENTS.md`, `AGENTS.local.md`, `docs/philosophy.md`,
  `tools/repo_shape.py`, [mechanized.md](/docs/rules/mechanized.md).

## Where it stands (2026-12-01)

- S0 is on main: [the taxonomy](/docs/plan/notes/cleaning-taxonomy-2026-11-18.md)
  (11 classes and the mechanization table).
- F341 (clerk retirement, owner McCarthy) and F1040 (module-level Python
  memos) are in review-fix rounds on branches `f341-tools` (lane 55) and
  `memos-f1040` (lane 56); `f341-docs` (lane 54) is merged into the first.
- Next: S1 (inventory by kind), then S2 (C++ detectors; tell Backus before
  `dead_refs`). The `formal/` clerk terms wait on Hopper.
