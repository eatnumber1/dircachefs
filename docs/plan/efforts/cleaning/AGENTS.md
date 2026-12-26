# cleaning effort (current foreman: McCarthy, foreman-28): index

An index of links, not copies: rules are homed once. The restart point is
[brief.md](brief.md).

## Slices

| Slice | What it does | State | Row |
|---|---|---|---|
| S0 | Define cleaning: the written taxonomy (definition, detection, mechanizable by what check, examples found here); [the note](/docs/plan/notes/cleaning-taxonomy-2026-11-18.md) | merged d24d83040 | F995 |
| S1 | Inventory: the cleaning found in this repository, by kind; [the note](/docs/plan/notes/cleaning-inventory-2026-12-26.md) | done | F995 |
| S2 | Detectors: the mechanized checks for each kind, in C++; `//tools:cited_files_test` | done | F995 |

## Where the work is

- The taxonomy of cleaning (S0):
  [cleaning-taxonomy-2026-11-18.md](/docs/plan/notes/cleaning-taxonomy-2026-11-18.md).
- The sibling mechanization effort: [index](/docs/plan/efforts/mechanization/AGENTS.md).
- Checks that exist: `tools/repo_shape.py`; the checked rules are in
  [mechanized.md](/docs/rules/mechanized.md).
- Messages and escalation: `docs/rules/index-foreman.md`.
