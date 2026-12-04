# Efforts and backlogs

Each effort has one owner and an index at `docs/plan/efforts/<name>/AGENTS.md`.
Foremen have permanent names
([foreman names](/docs/rules/process/foreman-names.md)); an effort keeps its
descriptive name when the work drifts. The old
number is shown once, for the transition.

`live-brief-jobs.tsv` maps named live briefs to follow-up jobs where the
filename does not identify the job. The standing owner briefs cover each
ongoing effort; containment's slice briefs follow its index's S1-S6 and S4
rows. `tools/agents/live_briefs.py` checks current ownership and open status;
the table alone never makes a closed job live. Other cited briefs use their
F-number filename or an extant unmerged branch. Local cache files not selected
stay local. Handoffs are dated snapshots, not replacements for current rules.

| Effort | Foreman |
|---|---|
| tooling | Hopper (was foreman-5) |
| failure-detection | Toueg (foreman-22; sub-foreman of Hopper) |
| namespace (was trial) | Liskov (was foreman-7; sub-foreman of Brooks from 2026-11-06) |
| tests | Hoare (was foreman-8) |
| external-suites | McKeeman (foreman-21; sub-foreman of Hoare; from 2026-11-07) |
| containment | Dijkstra (was foreman-9) |
| tracing | Floyd (was foreman-10) |
| observability | Lamport (was foreman-11) |
| dedup | Milner (was foreman-12; starts after 2026-11-06) |
| model-quality | Knuth (was foreman-13) |
| rules | Church (foreman-14; from 2026-11-05, split out of tests) |
| product | Brooks (foreman-15) |
| mechanization | Backus (foreman-16; from 2026-11-06) |
| cleaning | McCarthy (foreman-28; from 2026-11-16) |
| durability | Gray (foreman-17; sub-foreman of Brooks) |
| identity | Saltzer (foreman-24; sub-foreman of Brooks; from 2026-11-07) |
| kernel-boundary | Ritchie (foreman-25; sub-foreman of Brooks; from 2026-11-07) |
| quota | Erlang (foreman-20) |
| model-routes | Kleinrock (foreman-23) |
| runtime | Corbato (foreman-18) |
| review-pipeline | Fagan (foreman-19) |
| review-and-land | Hamming (foreman-26; reviews and lands, from 2026-11-08) |
| orchestrator-process | Weinberg (foreman-27; read-only post-review of Main's transcript; from 2026-11-14) |
| quota-architecture | Concierge (foreman-29; an interactive session of russ's; from 2026-12-04) |

## Live state

An effort's `AGENTS.md` holds only what stays true: its scope, links to the
rules and design notes that bear on it, and a pointer here (row F1282).
Live state is not to be written into it (row F1282 rewrites the prompts that
still hold some); each foreman reads it where it lives:

- Your open rows, in order: the rows listed in
  [ranking.tsv](/docs/plan/ranking.tsv) whose file in `docs/plan/followups/`
  names you as owner, in that file's order, then your other open rows by
  number. A row listed with no file yet is written before its work starts.
  A command to print this, `tools/agents/followups.py owned NAME`, is not
  yet built (row F1283).
- Your lanes: `~/.cache/dcfs/lane-owners.md`.
- Your branches, runs and waits: your handoff file, outside the repository.
- Main's messages override all three.

Reading files: [Read tool, not Bash, to print a
file](/docs/rules/process/read-tool-not-bash.md).

## Backlogs (no foreman yet)

| Backlog | Note |
|---|---|
| style-matcher | future effort |
| test-speed | future effort |
| clang-tooling | future effort |
| main-runner | future effort |
