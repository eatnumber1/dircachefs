# tools/embeddings: the deterministic half of the embeddings benchmark

Plan step 25.27. These are the deterministic baselines of the benchmark, their
ground truth and the inputs of use a, with their unit tests. Nothing here runs
in dcfs, the build or CI beyond these tests. The orchestrator ruled on
2026-10-24 (F65) that nothing in the repository runs an embedding model, so
the model half is not here. The note in
`docs/plan/notes/embeddings-benchmark-2026-10-24/` says what was left out and
how to restore it (its "Restoring the model runs" section).

```text
bazel test //tools/embeddings:all             # unit tests, lock check
```

- `baselines.py`: the deterministic methods: use 0 (normalized-token
  winnowing, call-multiset Jaccard), use a (BM25, file-glob and token
  triggers) and use c (IDF-weighted word and character n-gram overlap).
  `cpp_funcs.py`: the C++ function extractor use 0 reads. `rules.py`: the
  rule files.
- `derive_queries.py` (deleted with the review-findings tooling on
  2026-12-10) derived the use a inputs from `docs/plan/review-findings/`.
- `common.py`: paths and small helpers shared by the above.
- `requirements.in` and `requirements_lock.txt`: numpy, the one pip package
  these tools import, hashed. `bazel run //tools/embeddings:requirements.update`
  regenerates the lock. No test checks it: the check resolves against the live
  package index, so its verdict could change with no change in the tree. The
  weekly `lock-drift` job of `.github/workflows/ci.yml` runs the update and
  fails if the lock changes. They are read through
  `pip.parse` in `MODULE.bazel` (`embeddings_pip`).
- The inputs the tools commit are in the note's `data/`; the note's
  `README.md` says what each is.
