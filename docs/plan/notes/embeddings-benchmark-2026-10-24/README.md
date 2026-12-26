# Embeddings against deterministic baselines (step 25.27-exp)

`report.md` is the note: method, data sizes, results, the pairs and rules that
decide each verdict. This directory holds what it rests on.

Main kept only the deterministic half (`tools/embeddings/`: the baselines,
the function extractor and the query derivation) until 2026-12-26, when a
[finder in C++](../duplicate-finder-2026-12-26.md) replaced it;
`git log -- tools/embeddings` has it. The model runs, with their
pinned packages and weights, are not on main: no model earned a place there
(`report.md`, "Verdicts"). To regenerate the numbers, restore the benchmark
branch first (`report.md`, "Restoring the model runs"), then in that checkout:

```text
bazel run //tools/embeddings:benchmark
```

Bazel fetches the pinned Python packages (hashed lock) and model files
(`http_file` repositories with their sha256) itself; no host Python,
virtualenv or `~/.cache` directory is involved. It took about 2.5 hours on a
loaded 8-core host (one full run, 2026-10-24; the first run also downloads
torch and about 700 MB of weights). Nothing in dcfs, the build or CI depends
on it.

- `results/`: written by the benchmark, regenerated on every run; `report.md`
  quotes these. `use0.md`, `usea.md`, `usec.md` are the tables and the `.json`
  files the same numbers. `use*_unlabelled.txt` appears only when a top list has
  pairs with no hand label yet, and lists them with their text.
- `data/`: the inputs it commits.
  - `use0_families.tsv`: the known duplicate families (use 0 ground truth).
  - `use0_adjudication.tsv`, `use_c_adjudication.tsv`: pairs a person read
    and labelled (`dup`/`no`; `restates`/`no`), with the reason. A top-20 or
    flagged pair that is in neither this file nor the ground truth counts as
    unlabelled in the report, never as right.
  - `use_a_rows.tsv`, `use_a_queries.jsonl`: the use a rows of
    `docs/plan/review-findings.tsv` that have a `file:line` and a rule, the
    commit each was read at, the rules they name, and the code around the line
    at that commit. Derived once by
    `bazel run //tools/embeddings:derive_queries`
    (it needs git history, so the benchmark does not run it).

The results depend on the checkout: use 0 reads `dcfs/` and `bench/`, use a
reads `docs/rules/`, and use c reads `docs/rules/`, `.claude/` and
`CLAUDE.md`, so a later commit gives different numbers. The note says which
commit its numbers are from.
