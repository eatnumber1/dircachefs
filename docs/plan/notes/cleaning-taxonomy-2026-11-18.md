# Taxonomy of cleaning in dcfs

Researched by: agy/gemini-4-hydrogen-medium
Fact-checked by: agy/claude-sonnet-5-5-medium

The last section, "Fact-check record", lists what the fact-check and the
reviews changed in this note.

This note defines what "cleaning" means in dcfs, how each class is detected
and fixed, which existing checks cover it, and what mechanization
opportunities remain. It answers S0 of the cleaning effort
(`docs/plan/efforts/cleaning/brief.md:first-task-s0-define-what-cleaning-means`)
under the project's stance (`docs/philosophy.md:closure-not-sampling`,
`docs/rules/process/survey-and-name-mechanism.md`).

## How measurements were taken

Counts were taken in lane-28 on russ's machine, with read-only scans kept
under `.review/tmp/` (not committed) and `git`. Unless a bullet says otherwise
they are from the tree of `fa9a950ca` on 2026-11-18; the followup figures are
from the tree of `82905c597` with `origin/main` at `4dbd750d3` on 2026-11-28.
Two sources: the researcher's scans, and the fact-checker's recomputed figures
(marked "fact-checker" below), which the text prints where the two differ. A
count is a function of its method, so each states it:

- Dead path citations (class 1), fact-checker: tracked `docs/**/*.md`
  (excluding `docs/plan/notes/*/runs/*`), backticked or linked paths with the
  prefixes `dcfs/`, `bench/`, `tools/`, `test/`, `formal/`, `docs/`,
  `.claude/`, `.github/`, `.opencode/` and `third_party/`, any `:symbol` or
  `#anchor` stripped, directory prefixes accepted, against `git ls-files`.
- Followups (classes 5, 10 and 11): `tools/agents/followups.py:parse_files` on
  `read_dir` of `docs/plan/followups`, `is_open`, `is_done` and `parse_trigger`
  of that file, and `fired` on the subjects of `origin/main`; the open, done
  and neither counts, the class 11 scans and `fired` were run on 2026-11-28
  with those functions (`fired` lists a date row only when that day is on or
  after its date, so `F980` and `F989`, `date:2026-11-20`, appear from
  2026-11-20 and not on 2026-11-18).
- Slice tables (class 5): every `docs/plan/efforts/*/AGENTS.md` slice table
  against the state of the row it names (fact-checker).
- Allowlists (class 6), fact-checker: the 35 tracked `tools/*.txt` files, each
  list's path field against `git ls-files`. Bazel targets in the lists were not
  scanned.
- Unreferenced tools (class 2), fact-checker: `.py`, `.cc`, `.h`, `.sh` and
  `.bzl` files under `tools/` outside `_test`, `testdata` and `testonly`
  paths (244), and without the `_bad.cc` and `_good.cc` fixtures (223), for a
  basename mention elsewhere in the repository.
- Rule and check drift (class 8): `docs/rules/<topic>/*.md` front matter
  against `tools/repo_shape.py:CHECKS` and `docs/rules/mechanized.md`.

## Class 1: Dead references

1. **Definition**: Documentation, code comments, or bookkeeping rows that cite a
   file path, symbol, rule id, plan step, F-number, or Bazel target that no
   longer exists or has moved.
2. **Detection**: Cross-reference extracted path, symbol, target, and id tokens
   against `git ls-files`, symbol tables, and `BUILD.bazel` targets.
   Limitation (closure): regex extraction misses prose descriptions of renamed
   concepts that lack a path or symbol token, and cross-file symbol checks do
   not resolve C++ overload sets without an AST.
3. **Mechanizability**: Partially mechanized. Existing checks cover subsets:
   `tools/repo_shape.py:skill_links` checks `.claude/skills/**/*.md` links and
   anchors; `tools/repo_shape.py:agent_rule_indexes` checks `docs/rules/` paths
   in `AGENTS.md` and agent briefs; `tools/repo_shape.py:rule_index` checks
   topic-index links; `tools/repo_shape.py:stub_source_anchor` checks pinned
   guide anchors; `tools/agents/research_check.py:main` checks `path:symbol`
   in research notes when invoked. **To build**: a general doc-and-comment
   path/symbol reference checker (`dead_refs`, C++ or extending
   `tools/repo_shape.py`).
4. **Fix**: Update the reference to the new path/symbol if the target moved, or
   delete the stale claim/note if the referenced artifact was retired.
5. **Examples in this repository**: A scan of tracked `docs/**/*.md`
   (excluding `runs/`) for backticked or linked paths with the prefixes above,
   with any `:symbol` or `#anchor` stripped and directory prefixes accepted,
   found 503 occurrences in 112 files (351 distinct file-and-path pairs); none
   was under `docs/plan/review-findings/`. The count is a bound, not a
   measurement of rot: other ways of taking the tokens give 497 or over 1,400.
   Many hits are not rot (below), so the detector's first job is to separate
   them.
   - `docs/conformance.md:judgment-calls` cites `test/qemu/run-qemu.sh` and
     `test/qemu/kernel.bzl`, neither of which exists at that path.
   - **False positives the detector must allow**: a citation of a path at a
     pinned commit (`docs/maintainability.md` cites "183 rows of
     `review-findings.tsv` at 44f56f660"), of a file in an external tree
     (`test/test_signals.c` is an upstream libfuse file named in
     `docs/licenses.md`), or of a file a step has yet to create
     (`formal/Ideal.tla`, named in `docs/licenses.md` as a pending file of step
     12.16a). None of these is dead. The detector needs a form for "at a pin",
     "external" and "planned", which the citation rules
     (`docs/rules/style/cite-by-symbol.md`) partly give.

## Class 2: Obsolete, unused, or abandoned code and tooling

1. **Definition**: A tool, agent role, hook, skill, rule, config key, formal
   model element, or model entry with no remaining caller or user, including
   approved removals that stalled before finishing.
2. **Detection**: Reachability analysis from entry points (`BUILD.bazel`
   targets via `bazel query`, `.github/` workflows, `tools/githooks/commit-msg`,
   agent briefs, and live CLI dispatchers), plus scanning open `F*.tsv` rows
   whose `what` commands removal while the named symbol or file still has
   references. Limitation (closure): dynamic dispatch by string construction or
   external host cron/systemd units outside the repo can hide live callers.
3. **Mechanizability**: Mechanizable for static reachability and stalled
   removals. **To build**: (a) a Bazel-plus-repo reachability audit tool in C++
   using `bazel query` (`unused_targets`) and (b) a retirement-completion check
   (`stalled_removals`) that flags open `F*.tsv` removal rows whose target
   identifier still appears in tracked files.
4. **Fix**: Remove the unused code, config, skill, rule, and formal-model
   remnants in one slice, update callers, and close the governing followup row.
5. **Examples in this repository**:
   - **Worked example -- clerk-queue retirement**
     (`docs/plan/followups/F341.tsv`):
     russ approved removing `clerk-queue` on 2026-10-31, yet remnants remain
     across twelve files: `tools/agents/dashboard_lanes.py:clerk_items`,
     `tools/agents/dashboard_lanes.py:clerk_add`,
     `tools/agents/dashboard_lanes.py:clerk_drain`,
     `tools/agents/dashboard_lanes.py:clerk_queue`,
     `tools/agents/dashboard_lanes.py:clear_clerk_marker`,
     `tools/agents/dashboard_lanes.py:clerk_ask`, and constants
     `CLERK_BATCH`, `CLERK_BRIEF_HEAD`, `CLERK_MARKER`, `CLERK_CLOSING`;
     `tools/agents/sweeps.py:run_set` (calling `clerk-queue add`);
     `tools/agents/foreman_outbox.cc` (`"clerk-report"`);
     `tools/agents/model_chain.py:ROLES` (`"clerk"`);
     `tools/agents/cost_data.py:ROLES` (`"clerk"`);
     `tools/agents/config/model_chains.toml` (`[clerk]`);
     `formal/foreman.tla:EveryClerkItemEnds` and
     `formal/known_bugs/foreman_clerk.cfg` (plus
     `foreman_alias_clerk_report.cfg`, `foreman_fresh_clerk_report.cfg`);
     `.claude/skills/dcfs-clerk-batch/SKILL.md`; and
     `docs/rules/process/clerk-batches.md`. F341's own text
     (`docs/plan/followups/F341.tsv`) names the tool, its Stop hook and the
     triage fix-up, and says "hook edits are russ's: coordinate"; the
     model-chain, formal-model, skill and rule remnants are beyond what the row
     names, so the row's scope was narrower than the removal. That nothing
     mechanically tracked the remaining references is this note's inference,
     not a fact the row states.
   - **Unreferenced tooling file**: a basename scan of the non-test files under
     `tools/` is not a sound detector. By the fact-checker's count there are 244
     such files (223 without the `_bad.cc` and `_good.cc` fixtures), and the
     scan flags
     `tools/style_matchers/testonly/check_in_production_exempt.cc` along with 31
     `*_bad.cc` and `*_good.cc` fixtures, all reached only by a Bazel `glob`
     (`tools/style_matchers/BUILD.bazel:matcher_fixtures`). The detector must
     read the Bazel graph (`bazel query`), not basenames; the scan found no
     unreferenced tool that is not a glob fixture.

## Class 3: Duplicate code and tooling

1. **Definition**: Two or more functions, helpers, or tools that implement the
   same logic or perform the same build/check role with minor variation.
2. **Detection**: Normalized LLVM IR similarity (`tools/dedup/ir_sim.py:run`,
   `tools/dedup/ir_dups.py:main`) and deterministic token-winnowing /
   call-multiset Jaccard (`tools/embeddings/baselines.py`). An AST structural
   engine is planned (F428, open) and does not exist yet.
   Limitation (closure): IR similarity sees only compiled C++ translation units
   and misses Python/shell duplication; `llvm-sim` is deleted upstream: releases
   22.x and 23.x still ship it and the first release without it will be 24.x
   (`docs/plan/notes/dedup-plan-2026-11-02.md:update-2026-11-02-upstream-deleted-llvm-sim-russ-via-main`).
3. **Mechanizability**: Partially mechanized by `tools/dedup/ir_dups.py:main`
   and `tools/dedup/ir.bzl`. **To build**: replace `llvm-sim` in `tools/dedup`
   with a deterministic normalized-IR suffix-array matcher in C++ (F427) and
   add token-winnowing for Python/Starlark helpers.
4. **Fix**: Extract a shared helper or parameterize the differences into one
   code path.
5. **Examples in this repository**:
   - `tools/dedup/ir_sim.py:run` and `tools/dedup/ir_groups.py` already
     cluster duplicate IR regions across `//dcfs` and `//bench`; the migration
     off `llvm-sim` is in
     `docs/plan/notes/dedup-plan-2026-11-02.md:update-2026-11-02-upstream-deleted-llvm-sim-russ-via-main`.
     This note measured no duplicate itself: running the IR report is S1's job
     (the report needs Bazel).

## Class 4: Duplicate documentation (denormalized rules and facts)

1. **Definition**: Rules, procedures, or invariants restated in multiple
   Markdown files instead of living in one canonical rule file and being linked
   elsewhere (`docs/rules/agents/rules-homed-once.md`).
2. **Detection**: Deterministic n-gram / BM25 similarity between rule files
   under `docs/rules/` and prose in `docs/plan/efforts/`, `.claude/skills/`,
   and `docs/*.md`, plus attribution-pattern scanning. Limitation (closure):
   pure lexical overlap misses heavily paraphrased restatements; semantic
   embedding detectors require a determinism proof first
   (`docs/plan/notes/dedup-plan-2026-11-02.md:what-is-deterministic-and-how-it-is-shown`).
3. **Mechanizability**: Partially mechanized. `tools/repo_shape.py:rule_index`
   and `tools/repo_shape.py:agent_file_attributions` block `<a id="rule-...">`
   markers and `"russ, 20NN-"` attributions in agent/skill files. **To build**:
   a deterministic text-overlap detector (`doc_dup_rules`, extending
   `tools/embeddings/baselines.py` or a new C++ n-gram matcher) flagging high
   overlap with `docs/rules/` outside generated files.
4. **Fix**: Replace the restated prose with a link to the canonical
   `docs/rules/<topic>/NAME.md` file, or move a newly discovered rule into
   `docs/rules/`.
5. **Examples in this repository**:
   - None shown. The closest candidate is the cleaning brief's "no new Python
     tools" bullet
     (`docs/plan/efforts/cleaning/brief.md:rules-mccarthy-follows`):
     it links each rule's home and a row id but carries no source words or
     date, which `docs/rules/process/review-scope-of-a-row.md` asks of a
     pointer row (that rule's scope is followups rows, not brief bullets), and
     the rule against restating
     (`docs/rules/agents/rules-homed-once.md`) names agent files, skills and
     `CLAUDE.md`, not effort briefs. It is a weak candidate, not a shown
     breach. Whether the repository has restated rules is what the detector is
     for; S1 reports its first run. The embeddings baselines are lexical, and
     nothing shows them byte-identical across CPUs (the determinism bar of the
     dedup note), and the second embeddings round (F41) is shelved, so no
     result yet shows that they find a restated rule.

## Class 5: Stale derived artifacts and stale bookkeeping

1. **Definition**: Bookkeeping tables, followup rows, slice tables, or derived
   indexes whose state lags behind `main`, or plan tables that retell history
   instead of linking to it.
2. **Detection**: Cross-check `docs/plan/followups/F*.tsv` triggers and F-ids
   against `git log origin/main`, compare `docs/plan/efforts/*/AGENTS.md` slice
   tables against `F*.tsv` statuses, and measure `docs/plan/README.md` row
   lengths.
3. **Mechanizability**: Partially mechanized.
   `tools/repo_shape.py:followups_shape`
   and `tools/repo_shape.py:slice_tables` validate schema, and
   `tools/agents/followups.py:fired` lists fired triggers. **To build**: a
   cross-table consistency check (`bookkeeping_sync`) flagging (a) slice rows
   marked `queued`/`running`/`in review` whose `F*.tsv` row is `done`, (b)
   open `F*.tsv` rows whose `merged:STEP` or `closed:ID` trigger has already
   fired, and (c) `docs/plan/README.md` rows exceeding a length bound.
4. **Fix**: Close landed `F*.tsv` rows, update slice states to `merged`, and
   compress verbose `docs/plan/README.md` rows into short summaries + links.
5. **Examples in this repository**:
   - Of 838 followup files, `tools/agents/followups.py:is_open` counts 559 open
     (549 with the status word `open` and 10 with no status) and `is_done` 184;
     the other 95 are neither (44 `deleted`, 19 `superseded`, 8 `reopened`, 8
     `closed`, and 16 with other words). "Not done" is 654, which is not
     "open".
   - Four open rows have fired triggers (`followups.fired`, which lists open
     rows only, at the subjects of `origin/main`): `F130` (`merged:25.162`),
     `F1001` (`closed:F998`, with `docs/plan/followups/F998.tsv` `done`), and
     `F980` and `F989` (`date:2026-11-20`, the day the Max week resets). Each is
     a row that should be closed, moved or acted on; class 5's check lists
     them. `F35`, `F41`, `F56`, `F75` and `F103` carry fired-kind triggers too
     but are not open (class 11).
   - Slice tables lag their rows: a scan of every
     `docs/plan/efforts/*/AGENTS.md` table finds 17 rows in 9 efforts that say
     `queued`, `running` or `in review` while the row they name is `done`;
     identity alone has three (I1, I3, I4, naming the shared row `F297`, which
     may be an effort-wide row, so the count is an upper bound on drift).
   - `docs/plan/README.md` has two tables. The `## Order` table has 27 data
     rows, 17 of them over 200 characters, the longest 5025; the `## Milestones`
     table has 9 data rows, 7 over 200, the longest 629.

## Class 6: Dead entries in allowlists and shrink-only lists

1. **Definition**: Entries in `tools/*.txt` or `tools/repo_shape_*.txt` that
   name deleted files, removed symbols, or violations that no longer occur.
2. **Detection**: Compare every listed path, target, and count against the
   live tree and live tool outputs.
3. **Mechanizability**: Mostly mechanized. `tools/repo_shape.py:compare_counts`
   and `tools/style_checks.py` (`tools/style_checks_allow.txt`) already fail
   when a shrink-only list names a file or function whose violation count
   dropped or disappeared. **To build**: dead-entry checks for non-count
   allowlists (`tools/banned_symbols.txt`, `tools/licenses_allowed.txt`,
   `tools/raw_syscalls_names.txt`) to flag entries no longer matched anywhere.
4. **Fix**: Delete the stale line from the allowlist or shrink-only list.
5. **Examples in this repository**:
   - A scan of the 35 tracked `tools/*.txt` files (25 `repo_shape_*.txt` and 10
     others), keyed by each list's path field, found 0 dead file paths. Bazel
     targets in the lists were not scanned. `compare_counts` fails a list whose
     path vanished, and 13 call sites use it, so lists that pass through it
     cannot rot; the zero shows the state and does not itself show the cause.
     The lists that do not pass through it are the ones the check to build
     covers.

## Class 7: Machine and repository hygiene

1. **Definition**: Stale git branches, stashes, keep-refs, `__pycache__`
   directories, untracked scratch files outside `.review/`, and out-of-date
   generated files.
2. **Detection**: `git branch --merged origin/main`,
   `git branch -r --merged origin/main`, `git stash list`, filesystem
   walk for `__pycache__` / untracked leftovers, and generator dry-runs
   (`tools/rules_gen.py`).
3. **Mechanizability**: Partially mechanized.
   `tools/repo_shape.py:rule_indexes_stale`
   checks generated rule docs, and `tools/repo_shape.py:approved_binaries`
   checks tracked binary blobs. **To build**: a C++ or `repo_shape` hygiene
   sweep (`repo_hygiene`) reporting merged branches and untracked artifacts.
4. **Fix**: Delete merged branches after verifying no unmerged work, clear
   `__pycache__` and stray scratch files, and rerun generators with `--write`.
5. **Examples in this repository**:
   - Measured in lane-28 at `fa9a950ca`: 0 git stashes; 5 local branches merged
     into `origin/main` (`main` and four others); 10 remote branches merged
     (12 lines of `git branch -r --merged`, two being `origin/HEAD` and
     `origin/main`), none named `clerk-batch-*`; and 3 `__pycache__`
     directories (`tools/`, `tools/sbom/`, `tools/agents/`). Branches are
     per-clone state, so the counts say what a lane's repository holds, not
     the project's.

## Class 8: Rule and checklist drift

1. **Definition**: Divergence between `docs/rules/`, `docs/rules/mechanized.md`,
   actual checks in `tools/repo_shape.py` / `tools/style_matchers/`, and
   `docs/rules/checklist-*.md`.
2. **Detection**: Bidirectional set difference between rule `mechanized:`
   front matter and implemented checks, plus checklist-to-rule coverage audit.
3. **Mechanizability**: Partially mechanized.
   `tools/repo_shape.py:rule_mechanized`
   verifies that a rule's `mechanized:` value names a real check, and
   `tools/repo_shape.py:checklists` / `checklist_briefs` check checklist link
   structure. **To build**: bidirectional check-to-rule verification
   (`check_to_rule`) so every check in `tools/repo_shape.py:CHECKS` and
   `tools/style_matchers/` maps back to a rule file. The repository already
   gives this to Backus: S2 of the mechanization effort, row F555
   (`docs/plan/efforts/mechanization/AGENTS.md`), is "F300 mapping: each check
   names its rule file and the rule's `mechanized:` names the check, with a
   two-way `repo_shape` check" (F300 is Church's row). `check_to_rule` is that
   two-way check, so it is Backus's S2 unless a handover is recorded in F555 or
   a new row. A message from Backus to McCarthy says it is McCarthy's; it is not
   in the repository: UNVERIFIED.
4. **Fix**: Add missing `mechanized:` front matter to the rule file, regenerate
   `docs/rules/mechanized.md` via `//tools:rules_gen`, or retire dead rules.
5. **Examples in this repository**:
   - Of 589 rule files under `docs/rules/<topic>/` (names not starting with
     `_`), 37 set `mechanized:` to a check and 548 set `mechanized: none`; the
     other 4 (`docs/rules/slices/errors.md`, `evidence.md`, `facts.md`,
     `tests.md`) have no front matter at all.
   - Of 53 checks in `tools/repo_shape.py:CHECKS`, 35 are not named in
     `docs/rules/mechanized.md` (for example `third_party_readmes`,
     `guest_sleeps`, `long_lines`, `repo_line_citations`, `model_ids`).

## Class 9: Code that breaks a frozen or banned pattern

1. **Definition**: Existing code or pending debt that violates a ratified ban
   or freeze (such as `PENDING_CHECKS` or shrink-only debt lists). A ban on
   module-level Python memos is a candidate: no rule file under `docs/rules/`
   homes one (a `git grep` of `docs/rules` for memos and `lru_cache` finds
   none; `tools/repo_shape.py:python_frozen` freezes new Python tools, not
   memos). Church homes it; the check has no rule to name in `mechanized:`
   until he does.
2. **Detection**: AST or `clang-query` matchers over tracked sources, plus
   auditing `tools/repo_shape.py:PENDING_CHECKS` and `tools/repo_shape_*.txt`
   debt totals.
3. **Mechanizability**: Mechanizable. **To build**: AST check for module-level
   `@functools.cache` / `@functools.lru_cache` (`banned_python_memos`), and
   promotion of `tools/repo_shape.py:waiting_loops` from `PENDING_CHECKS` into
   `CHECKS` once remaining sites are cleared.
4. **Fix**: Replace module-level memos with explicit per-run state, clear
   `waiting_loops` sites, and burn down shrink-only debt lists.
5. **Examples in this repository**:
   - Module-level memos in Python: `tools/banned_symbols.py:referrers_by_symbol`
     and `tools/banned_symbols.py:data_referrers_by_symbol`
     (`@functools.cache`),
     `tools/mutation/arid.py:mask` (`@functools.lru_cache`), and
     `tools/repo_shape.py:_cached_cxx_comment_lines`,
     `_cached_shell_comment_lines`, `_cached_python_comment_lines`, and
     `_cached_docstring_lines` (`@functools.lru_cache`).
   - Pending check: `tools/repo_shape.py:PENDING_CHECKS` still holds
     `waiting_loops`.
   - Shrink-only debt: 23 non-empty `tools/repo_shape_*.txt` lists remain
     (largest: `tools/repo_shape_python_files.txt` with 441 entries,
     `tools/repo_shape_long_lines.txt` with 211 entries,
     `tools/repo_shape_step_numbers.txt` with 196 entries).
   - Frozen monolith: `tools/agents/foreman.py` (6087 lines, frozen by
     `docs/rules/process/foreman-py-freeze.md`).
   - Residual `TODO` comments: `git grep -w TODO` over `dcfs/`, `test/` and
     `tools/` gives 6 hits, 4 of them comments (`dcfs/backing.cc`,
     `dcfs/dir_cache_fs.cc`, `dcfs/dir_cache_fs_test.cc`,
     `tools/repo_shape.py`); the other 2, in `test/qemu/guest/`, mention
     pjdfstest's own TODO checks.

## Class 10: Unbounded accumulation of historical artifacts

1. **Definition**: Completed `done` followup files, historical research notes,
   and per-review finding logs that accumulate without archival or lifecycle
   bounds, inflating scans and agent context.
2. **Detection**: Count tracked files under `docs/plan/followups/` marked
   `done` and age/status of `docs/plan/notes/` and `docs/plan/review-findings/`.
3. **Mechanizability**: Mechanizable for reporting (`history_bloat` threshold
   check). Policy for archiving vs keeping `done` rows requires a Church/Main
   ruling.
4. **Fix**: Archive or compact `done` followup rows and superseded notes after
   a retention window, or index them separately from active plan state.
5. **Examples in this repository**:
   - `docs/plan/notes/` holds 863 tracked files and `docs/plan/followups/`
     holds 838 files (184 `done`, 95 more neither open nor done, of which 8
     are `reopened` and live, class 11).

## Class 11: Followup status the tools do not model

1. **Definition**: A followup row whose free-text status word is neither
   `open` nor `done`, so `followups.py:is_open` and `fired` treat it as not
   open, and for which that reading is wrong or leaves dead weight: (a) a
   terminal row (`superseded`, `shelved`, `deleted`) whose trigger is still of
   a kind `fired` would act on (`merged:`, `closed:` or `date:`), which only a
   reader's scan sees, since `followups.fired` skips every row that is not
   open; and (b) a live row the tools hide: `reopened`, which `is_open` does
   not count and `fired` never lists.
2. **Detection**: Parse every row with `tools/agents/followups.py:parse_files`;
   list (a) rows neither open nor done whose `parse_trigger` reads `merged`,
   `closed` or `date` (a `done` row keeps its trigger as a record and is
   exempt), and (b) rows whose status word is `reopened`.
3. **Mechanizability**: Mechanizable. **To build**: extend the `followups_shape`
   check (or its C++ replacement) with a status vocabulary, so a status
   outside it is a finding, a row neither open nor done with a trigger of those
   three kinds is a finding (a `done` row is not), and `is_open` counts
   `reopened`. The vocabulary is Main's to
   rule (it is free text today); `followups.py` is Hopper's.
4. **Fix**: Clear the trigger of a terminal row, or put the row's status in
   the vocabulary; read a `reopened` row as open.
5. **Examples in this repository**: (a) `F35` (`superseded: by 25.128`),
   `F41` (`shelved: russ, 2026-10-24`), `F56`, `F75` and `F103` (each
   `deleted (russ, 2026-10-30: process cut)`) carry `merged:` triggers whose
   step is among the first tokens of `origin/main`'s subjects
   (`followups.py:step_of_subject`, which yields `25.27` as well as
   `25.27-0`); they are the only five rows of this narrowed scan. The
   unnarrowed scan (every row that is not open) also matches 15 `done` rows
   (F31, F34, F43, F46, F59, F62, F63, F64, F65, F74, F77, F78, F851, F852,
   F1002), 20 in all; the 15 `done` rows are exempt.
   (b) Eight rows are `reopened` (`F5`, `F6`, `F144`, `F158`, `F170`, `F211`,
   `F216`, `F282`); none has a structured trigger, so none is lost to `fired`
   today, but all eight are missing from every open count.

## Mechanization opportunities

| Class | Check to build | Extends / Prior art | Language | Size | Needs from other foremen |
|---|---|---|---|---|---|
| 1. Dead references | `dead_refs` (docs/comments path & symbol check, with forms for "at a pin", "external", "planned") | `tools/repo_shape.py:skill_links`, `tools/agents/research_check.py:main` | C++ (or `repo_shape.py`) | medium | Backus: McCarthy builds it and tells him before starting, so his citation-forms work (S1, row F554, `docs/plan/efforts/mechanization/AGENTS.md`) does not duplicate it (Backus's message to McCarthy, not in the repository: UNVERIFIED) |
| 2. Obsolete code/tooling | `unused_targets` (`bazel query` reachability; a basename scan is unsound because of glob fixtures) | `bazel query`, `tools/repo_shape.py:guest_scripts_used` | C++ | medium | Hopper (build/land integration) |
| 2. Stalled removals | `stalled_removals` (open removal `F*.tsv` vs tree) | `tools/agents/followups.py:read_dir` | C++ | small | Hopper (`followups.py` owner) |
| 3. Duplicate code | Normalized-IR suffix-array matcher (F427) | `tools/dedup/ir_sim.py:run`, `tools/dedup/ir_dups.py:main` | C++ | large | Milner (F427 / dedup effort) |
| 4. Duplicate docs | `doc_dup_rules` (n-gram / BM25 vs `docs/rules/`) | `tools/embeddings/baselines.py` | C++ | medium | Backus says he holds a one-owner-per-fact check (not found in the repository: UNVERIFIED); unbuilt here until he and McCarthy agree who has it; Church (rule wording) |
| 5. Stale bookkeeping | `bookkeeping_sync` (`slice_tables` vs `F*.tsv`, `README.md` len) | `tools/repo_shape.py:slice_tables`, `followups_shape` | C++ (or `repo_shape.py`) | small | Hopper, Main (plan conventions) |
| 6. Dead allowlists | Dead-entry check for non-count `tools/*.txt` | `tools/repo_shape.py:compare_counts` | C++ (or `repo_shape.py`) | small | Backus (style allowlists) |
| 7. Repo hygiene | `repo_hygiene` (merged branches, stray `__pycache__`) | `git branch --merged`, `tools/repo_shape.py:approved_binaries` | C++ | small | Hopper (lane/git hygiene) |
| 8. Rule/check drift | `check_to_rule` (bidirectional `CHECKS` <-> `docs/rules/`) | `tools/repo_shape.py:rule_mechanized` | Python (`repo_shape.py`) | small | Backus: it is his S2 (row F555) unless a handover is recorded there or in a new row; a message saying otherwise is UNVERIFIED (class 8); covers the four rule files with no front matter; Church (rule wording) |
| 9. Banned patterns | `banned_python_memos` + promote `waiting_loops` | `tools/repo_shape.py:PENDING_CHECKS` | Python / C++ | small | Backus (style checks); Church to home the memo ban as a rule file first |
| 10. History bloat | `history_bloat` (report `done` `F*.tsv` / note counts) | `tools/agents/followups.py` | C++ | small | Main, Church (archival policy) |
| 11. Followup status the tools do not model | status vocabulary, terminal-row trigger and `reopened` checks in `followups_shape` | `tools/repo_shape.py:followups_shape`, `tools/agents/followups.py:parse_files` | Python (`repo_shape.py`) or C++ | small | Main (the status vocabulary), Hopper (`followups.py`) |

## Fact-check record

**Fact-check** (`agy/claude-sonnet-5-5-medium`, on `fa9a950ca`): 36 claims
supported, 25 not supported, 3 it could not tell. The draft changed:
the dead-citation count (424 in 111 files did not reproduce; 503 in 112 now,
with false positives named); "654 open" (see below); the six "open" rows with
fired triggers; "3 slice rows" (17 rows in 9 efforts); the README table counts
(two tables); 225 tool files and 31 allowlists (244 and 35); the branch counts
and the `clerk-batch-*` branches that do not exist; "ten files" (twelve);
`sweeps.py:main` (`run_set`); the cites `AGENTS.md:working-in-this-repository`
and `dedup-plan:order`; class 4's only example (none shown); the licenses
examples (false positives); 5 TODOs (4 comments); 862 notes (863); and the
claim that the memo ban is ratified (no rule file homes it). The checker has
not re-read the edits. Open from its report: the Bazel targets in the
allowlists were not scanned, and an AST engine is not built.

**Review, tip `82905c597`** (a correctness reviewer and a style reviewer, 12
items), changed: the four open rows with fired triggers (the draft said one);
the `reopened` rows, which the draft counted as terminal and which are live
(class 11 now covers them and the terminal rows with a fired-kind trigger);
that `followups.fired` skips every row that is not open; class 11's detection;
the owner of `check_to_rule` (this round named McCarthy; the next round
reversed it, see below) and the attribution of Backus's words (marked
UNVERIFIED, since they are in no file); the drop of F1040 and of the memo
ruling's text; class 4's report of the fact-check; the method section; the
changelog sentences inside classes (kept here only); and the index link.
Counts recomputed here: `is_open` gives 559 (549 `open`, 10 with no status),
`is_done` 184, neither 95. The fact-check's 549 and 105, which the review
repeated, left out the 10 rows with no status.

**Review, tip `b0d9001cd`**, changed: each count names its tree and day (the
followup figures and `fired` were run on 2026-11-28 at `82905c597`, with
`origin/main` at `4dbd750d3`); class 11's detection and its check to build
read "neither open nor done", so the 15 `done` rows that carry a trigger are
exempt and the scan's 20 matches reduce to the 5 findings; and the owner of
`check_to_rule`. The current owner is Backus: row F555, S2 of the mechanization
effort, already asks for that two-way check, and no handover is recorded.
Class 8 and the table's row 8 say so.

