# Taxonomy of cleaning in dcfs

Researched by: agy/gemini-4-hydrogen-medium

This note defines what "cleaning" means in dcfs, how each class is detected
and fixed, which existing checks cover it, and what mechanization
opportunities remain. It answers S0 of the cleaning effort
(`docs/plan/efforts/cleaning/brief.md:first-task-s0-define-what-cleaning-means`)
under the project's stance (`docs/philosophy.md:closure-not-sampling`,
`docs/rules/process/survey-and-name-mechanism.md`).

## How measurements were taken

All repository counts below were measured on branch `cleaning-s0` at the
working tree head using read-only Python scripts in `.review/tmp/` (not
committed) and `git`:

- Dead path citations in `docs/`: scanned tracked `docs/**/*.md` (excluding
  `docs/plan/notes/*/runs/*`) for backticked or linked paths starting with
  `dcfs/`, `bench/`, `tools/`, `test/`, `formal/`, `docs/`, `.claude/`,
  `.github/`, `.opencode/`, or `third_party/` against `git ls-files`.
- Followup and slice consistency: parsed all `docs/plan/followups/F*.tsv`
  files (`tools/agents/followups.py:read_dir` format), compared `merged:STEP`
  and `closed:ID` triggers and F-ids against `git log origin/main --format=%s`,
  and compared `docs/plan/efforts/*/AGENTS.md` slice tables against done rows.
- Allowlist and shrink-only checks: parsed all 31 `tools/*.txt` and
  `tools/repo_shape_*.txt` files for tracked paths and `BUILD.bazel` targets.
- Unreferenced tools: scanned non-test, non-fixture `.py`, `.cc`, `.h`, `.sh`,
  and `.bzl` files under `tools/` for basename/stem mentions elsewhere in the
  repository.
- Rule and check drift: compared `docs/rules/<topic>/*.md` `mechanized:` front
  matter against `tools/repo_shape.py:CHECKS` and `docs/rules/mechanized.md`.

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
5. **Examples in this repository**: Our scan of `docs/**/*.md` (excluding
   `runs/`) found 424 dead path citations across 111 files (all 424 outside
   `docs/plan/review-findings/`):
   - `docs/conformance.md:judgment-calls` cites `test/qemu/run-qemu.sh` and
     `test/qemu/kernel.bzl`, neither of which exists at that path.
   - `docs/licenses.md:inventory` cites `test/test_signals.c` and
     `formal/Ideal.tla`, which no longer exist.
   - `docs/maintainability.md:10-review-process-and-the-findings-ledger` cites
     `docs/plan/review-findings.tsv` (replaced by `docs/plan/review-findings/`
     per `docs/rules/process/track-review-findings.md`).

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
     across ten files: `tools/agents/dashboard_lanes.py:clerk_items`,
     `tools/agents/dashboard_lanes.py:clerk_add`,
     `tools/agents/dashboard_lanes.py:clerk_drain`,
     `tools/agents/dashboard_lanes.py:clerk_queue`,
     `tools/agents/dashboard_lanes.py:clear_clerk_marker`,
     `tools/agents/dashboard_lanes.py:clerk_ask`, and constants
     `CLERK_BATCH`, `CLERK_BRIEF_HEAD`, `CLERK_MARKER`, `CLERK_CLOSING`;
     `tools/agents/sweeps.py:main` (calling `clerk-queue add`);
     `tools/agents/foreman_outbox.cc` (`"clerk-report"`);
     `tools/agents/model_chain.py:ROLES` (`"clerk"`);
     `tools/agents/cost_data.py:ROLES` (`"clerk"`);
     `tools/agents/config/model_chains.toml` (`[clerk]`);
     `formal/foreman.tla:EveryClerkItemEnds` and
     `formal/known_bugs/foreman_clerk.cfg` (plus
     `foreman_alias_clerk_report.cfg`, `foreman_fresh_clerk_report.cfg`);
     `.claude/skills/dcfs-clerk-batch/SKILL.md`; and
     `docs/rules/process/clerk-batches.md`. The removal
     stalled because F341 depended on coordinated hook edits and nothing
     mechanically tracked remaining references to `clerk-queue` / `clerk`.
   - **Unreferenced tooling file**: Our scan of 225 non-test, non-fixture files
     under `tools/` found 1 file with no reference elsewhere:
     `tools/style_matchers/testonly/check_in_production_exempt.cc` (included
     only via `glob` in `tools/style_matchers/BUILD.bazel:matcher_fixtures`).

## Class 3: Duplicate code and tooling

1. **Definition**: Two or more functions, helpers, or tools that implement the
   same logic or perform the same build/check role with minor variation.
2. **Detection**: Normalized LLVM IR similarity (`tools/dedup/ir_sim.py:run`,
   `tools/dedup/ir_dups.py:main`), AST structural hashing, and deterministic
   token-winnowing / call-multiset Jaccard (`tools/embeddings/baselines.py`).
   Limitation (closure): IR similarity sees only compiled C++ translation units
   and misses Python/shell duplication; `llvm-sim` was also removed upstream
   after LLVM 22/23 (`docs/plan/notes/dedup-plan-2026-11-02.md:update-2026-11-02-upstream-deleted-llvm-sim-russ-via-main`).
3. **Mechanizability**: Partially mechanized by `tools/dedup/ir_dups.py:main`
   and `tools/dedup/ir.bzl`. **To build**: replace `llvm-sim` in `tools/dedup`
   with a deterministic normalized-IR suffix-array matcher in C++ (F427) and
   add token-winnowing for Python/Starlark helpers.
4. **Fix**: Extract a shared helper or parameterize the differences into one
   code path (`AGENTS.md:working-in-this-repository`).
5. **Examples in this repository**:
   - `tools/dedup/ir_sim.py:run` and `tools/dedup/ir_groups.py` already
     cluster duplicate IR regions across `//dcfs` and `//bench`;
     `docs/plan/notes/dedup-plan-2026-11-02.md:order` documents the pending
     migration off `llvm-sim`.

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
   - `docs/plan/efforts/cleaning/brief.md:rules-mccarthy-follows` restates
     the C++-over-shell / no-new-Python rule and the foreman.py freeze inline
     alongside links to `docs/rules/style/cpp-over-shell.md`
     and `docs/rules/process/foreman-py-freeze.md`.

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
   - Of 838 followup files (654 open, 184 done), 6 open rows (`F35`, `F41`,
     `F56`, `F75`, `F103`, `F130`) have `merged:STEP` triggers whose `STEP`
     already appears on `origin/main`, and 1 open row (`F1001`) has
     `closed:F998` while `docs/plan/followups/F998.tsv` is `done`.
   - 3 effort slice rows still say `queued` or `in review` while their
     followup row is `done`: `docs/plan/efforts/identity/AGENTS.md` (`F297`),
     `docs/plan/efforts/rules/AGENTS.md` (`F532`), and
     `docs/plan/efforts/tests/AGENTS.md` (`F431`).
   - `docs/plan/README.md:order` has 38 table rows, 24 longer than 200
     characters (max 5025 characters).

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
   - Our scan across 31 `tools/*.txt` and `tools/repo_shape_*.txt` lists found
     0 dead file paths and 0 dead Bazel targets, demonstrating that
     `tools/repo_shape.py:compare_counts` already prevents path rot in
     count-based lists.

## Class 7: Machine and repository hygiene

1. **Definition**: Stale git branches, stashes, keep-refs, `__pycache__`
   directories, untracked scratch files outside `.review/`, and out-of-date
   generated files.
2. **Detection**: `git branch --merged origin/main`, `git branch -r --merged
   origin/main`, `git stash list`, filesystem walk for `__pycache__` /
   untracked leftovers, and generator dry-runs (`tools/rules_gen.py`).
3. **Mechanizability**: Partially mechanized.
   `tools/repo_shape.py:rule_indexes_stale`
   checks generated rule docs, and `tools/repo_shape.py:approved_binaries`
   checks tracked binary blobs. **To build**: a C++ or `repo_shape` hygiene
   sweep (`repo_hygiene`) reporting merged branches and untracked artifacts.
4. **Fix**: Delete merged branches after verifying no unmerged work, clear
   `__pycache__` and stray scratch files, and rerun generators with `--write`.
5. **Examples in this repository**:
   - Measured in lane-28: 0 git stashes, 6 local branches merged into
     `origin/main`, 12 remote branches merged into `origin/main` (including
     `origin/clerk-batch-1`, `origin/clerk-batch-2`), and 3 `__pycache__`
     directories in the checkout.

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
   (`check_to_rule`, owned by Backus in
   `docs/plan/efforts/mechanization/AGENTS.md`
   slice S2 / F300) so every check in `tools/repo_shape.py:CHECKS` and
   `tools/style_matchers/` maps back to a rule file.
4. **Fix**: Add missing `mechanized:` front matter to the rule file, regenerate
   `docs/rules/mechanized.md` via `//tools:rules_gen`, or retire dead rules.
5. **Examples in this repository**:
   - Of 589 rule files under `docs/rules/<topic>/`, 37 set `mechanized:` and
     548 set `mechanized: none`.
   - Of 53 checks in `tools/repo_shape.py:CHECKS`, 35 are not named in
     `docs/rules/mechanized.md` (for example `third_party_readmes`,
     `guest_sleeps`, `long_lines`, `repo_line_citations`, `model_ids`).

## Class 9: Code that breaks a frozen or banned pattern

1. **Definition**: Existing code or pending debt that violates a ratified ban
   or freeze (such as module-level Python memos, `PENDING_CHECKS`, or
   shrink-only debt lists).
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
   - Residual `TODO` comments: 5 across `dcfs/`, `test/`, and `tools/`
     (e.g., `dcfs/backing.cc`, `dcfs/dir_cache_fs.cc`).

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
   - `docs/plan/notes/` holds 862 tracked files and `docs/plan/followups/`
     holds 838 files (184 already `done`).

## Mechanization opportunities

| Class | Check to build | Extends / Prior art | Language | Size | Needs from other foremen |
|---|---|---|---|---|---|
| 1. Dead references | `dead_refs` (docs/comments path & symbol check) | `tools/repo_shape.py:skill_links`, `tools/agents/research_check.py:main` | C++ (or `repo_shape.py`) | medium | Backus (style/doc rule overlap) |
| 2. Obsolete code/tooling | `unused_targets` (`bazel query` reachability) | `bazel query`, `tools/repo_shape.py:guest_scripts_used` | C++ | medium | Hopper (build/land integration) |
| 2. Stalled removals | `stalled_removals` (open removal `F*.tsv` vs tree) | `tools/agents/followups.py:read_dir` | C++ | small | Hopper (`followups.py` owner) |
| 3. Duplicate code | Normalized-IR suffix-array matcher (F427) | `tools/dedup/ir_sim.py:run`, `tools/dedup/ir_dups.py:main` | C++ | large | Milner (F427 / dedup effort) |
| 4. Duplicate docs | `doc_dup_rules` (n-gram / BM25 vs `docs/rules/`) | `tools/embeddings/baselines.py` | C++ | medium | Backus, Church (rule wording) |
| 5. Stale bookkeeping | `bookkeeping_sync` (`slice_tables` vs `F*.tsv`, `README.md` len) | `tools/repo_shape.py:slice_tables`, `followups_shape` | C++ (or `repo_shape.py`) | small | Hopper, Main (plan conventions) |
| 6. Dead allowlists | Dead-entry check for non-count `tools/*.txt` | `tools/repo_shape.py:compare_counts` | C++ (or `repo_shape.py`) | small | Backus (style allowlists) |
| 7. Repo hygiene | `repo_hygiene` (merged branches, stray `__pycache__`) | `git branch --merged`, `tools/repo_shape.py:approved_binaries` | C++ | small | Hopper (lane/git hygiene) |
| 8. Rule/check drift | `check_to_rule` (bidirectional `CHECKS` <-> `docs/rules/`) | `tools/repo_shape.py:rule_mechanized` | Python (`repo_shape.py`) | small | Backus (owns S2 / F300), Church |
| 9. Banned patterns | `banned_python_memos` + promote `waiting_loops` | `tools/repo_shape.py:PENDING_CHECKS` | Python / C++ | small | Backus (style checks) |
| 10. History bloat | `history_bloat` (report `done` `F*.tsv` / note counts) | `tools/agents/followups.py` | C++ | small | Main, Church (archival policy) |
