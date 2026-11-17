# mechanization effort (current foreman: Backus, foreman-16): index

An index of links, not copies: rules are homed once. The restart point is
[brief.md](brief.md).

## Slices

| Slice | What it does | State | Row |
|---|---|---|---|
| S0 | Brief, effort index, README row | in review | F553 |
| S1 | Doc linter: line length, wrapping, citation forms, link validity, banned phrasings; first piece `ascii_only` (shrink-only list, rule ascii-only) | in review | F554 |
| S2 | F300 mapping: each check names its rule file and the rule's `mechanized:` names the check, with a two-way `repo_shape` check (Church owns the rule side) | queued | F555 |
| S3 | F301: rank the recurring finding classes of `review-findings.tsv` (with Knuth's recall data) and mechanize the most frequent; ranking done, [note](/docs/plan/notes/mechanization-finding-classes-2026-11-06.md) | running | F552 |
| S4 | Clang-tidy configuration audit: which rules a stock check already covers | queued | F556 |
| S5 | Custom clang checks and style matchers, on Milner's 25.160c tooling build | queued | F557 |
| S6 | Mutation-style evidence for every new check (with Hoare) | queued | F558 |

## Where the work is

- Checks: `tools/repo_shape.py`, `tools/style_matchers/`, `tools/banned_symbols.txt`;
  the list of checked rules is [mechanized.md](/docs/rules/mechanized.md).
- Findings to mine: `docs/plan/review-findings/` (one file per review).
- Messages and escalation: `docs/rules/index-foreman.md`.
