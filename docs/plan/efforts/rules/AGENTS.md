# rules effort (current foreman: Church, foreman-14): index

An index of links, not copies: rules are homed once. The restart point is
[brief.md](brief.md).

## Slices

| Slice | What it does | State | Row |
|---|---|---|---|
| S0 | Brief, effort index, README row | merged 01144672 | F500 |
| S1 | Sub-foremen rule, linked from index-foreman.md | merged 01144672; review resumed 2026-11-05 (Knuth audit) | F500 |
| S2 | The five requirement rules russ approved on 2026-11-05 | split 2026-12-22 | F501, F4029, F4030 |
| S3 | Timer and retry allowlist rule and check | queued | F502 |
| S4 | Key-path rule and check | queued | F503 |
| S5 | Tooling pulls its weight rule and the `payoff:` check | queued | F504 |
| S7 | Commit-subject `process:` prefix gap | queued | F505 |
| S8 | Slice-table check covers every effort index | queued | F506 |
| S9 | Standards survey: which dcfs checks apply to tools | queued | F507 |
| S10 | F300: audit checks against rules, two-way check | queued | F300 |
| S11 | Root principles on new and touched rules | queued | F508 |
| S12 | The rule report every N merges | queued | F509 |
| S13 | Main's private-memory rulings become rule files: [plan](/docs/plan/notes/main-memory-sweep-2026-11-05.md) | in review | F511 |
| S14 | Clean-boot rule, drill cover Main and interactive foremen | queued | F512 |
| S15 | Routing duty rule for the observability effort | merged 624c5d5e | F513 |
| S16 | Rules review role, then run on the unlanded rules of 2026-11-05 | in review | F517 |
| S17 | Rules review check in merge_lane | queued | F518 |
| S18 | Reviewed slices: reviews to convergence, MERGE-AFTER-FIXES (retired by F875), picky reviewers wanted | in review | F519 |
| S19 | [Review without sampling](/docs/plan/notes/review-without-sampling-2026-11-05.md): design note | in review | F527 |
| S20 | DeepSeek and kimi-k3 MERGE decides only while its screen passes | in review | F532 |
| S21 | Main hears no acknowledgements or progress; the digest | in review | F567 |

## Where the work is

- Rule files: `docs/rules/<topic>/NAME.md`; indexes `docs/rules/index-*.md`;
  checklists `docs/rules/checklist-*.md`. Generator `tools/rules_gen.py`,
  checks `tools/repo_shape.py`.
- Messages and escalation: `docs/rules/index-foreman.md`.
- Sub-foremen: [rule](/docs/rules/process/sub-foremen.md).
