# Pending bookkeeping, OpenCode session of 2026-10-21

Still in flight only, after clerk batch 61 (2026-10-21). Everything else
from this session has landed in the plan, the log and the ledger.

- 26.46 fix (dcfs-protocol, Opus 5.5 high, session
  `ses_e9e2d30c1ffe0OUqxPY2vm1tHG`), running on lane-2 `step-26.46`. Its
  ledger row says "running". When it finishes, update that row's verdict,
  cost and tokens, and log the outcome.
- Model trial, remaining runs: free models' decomposed and full-brief
  results are partial until the daily cap resets. The trial scripts
  (`~/.cache/dcfs-trial/run_*.sh`) stop on the first failure and on any
  usage-limit error; failed runs are cleared, never scored. After the cap
  resets, rerun the missing free-model runs, rescore T1, and update the
  aggregate ledger row `model-trial-2026-10-21`.
- 12.25 style review round 1 (Haiku 5.5 high, session
  `ses_e9e0e451dffeqetfW6u07cCKdN`, the first real review on Haiku after
  the trial): fix first, 6 should, 4 nit; record all ten in
  `review-findings.tsv` (the findings block is in that session's answer)
  and a ledger row. Orchestrator ruling on its Q1: `small_test` stays in
  the largest class (2-worker estimate 72 % of its 900 s timeout; a loaded
  run took 12 minutes); 12.25's plan text gains the criterion "a target
  whose 2-worker estimate exceeds 70 % of its timeout is largest". Fix
  round running in the implementer's session
  `ses_e9e1b4dccffenXkPqfQ46HgH2c`.
- 12.25 style review round 2 (same Haiku session): fix first; round-1
  findings all fixed; new: 5 should, 3 nit, 1 preference (findings block
  in the session's answer; record in `review-findings.tsv`). Its Q1, ruled
  by the orchestrator as option (a) under russ's "brittle tools are not
  acceptable": `test_first_tool` cannot judge a tests-only commit with
  Starlark tests (file rule, package load failure at the first commit,
  owners limited to cc/py/sh tests), so a new step 25.83 fixes the tool
  first (dcfs-implementer, lane-4 `step-25.83`, session
  `ses_e9dfd3595ffe4Owqxv1H5UOQGE`; add it to the phase file and the
  README queue before 12.25), and 12.25 merges after it. The preference
  (`_classes_impl` comparing against `tlc_tags`) is not adopted: a test
  states its expected values independently. lane-3 and lane-4 hold an
  untracked `.scratch/` of unknown origin that makes the tool refuse the
  tree; move it aside (not delete) before running the tool there.
- 25.83 review rounds 1 and 2 (Haiku 5.5 high, session
  `ses_e9df17d46ffeZy6Q0bi91eFMyd`): both fix first; record both findings
  blocks in `review-findings.tsv`. Round 1's question ruled option A
  (`*_test.bzl` owned by the tests of every package `rbuildfiles`
  returns); round 2's macro allowance and exit-3 findings ruled per the
  reviewer's narrowest fixes (fail closed; `qemu_cc_test` calls in an
  unloaded package are refused). Failed review twice, so escalated from
  dcfs-implementer to dcfs-protocol (CLAUDE.md), session
  `ses_e9dd65cc9ffea6FyXNujH6wEdu`. The clerk applies the new 4a sentence
  in `docs/plan/process.md:197-199` once the protocol agent gives it.
- 25.27 (duplicate-code gates), russ, 2026-10-21: "let's also include
  embedding models as a consideration. A small, CPU-only model could be
  run under Blaze in CI." And: "In general, I want mechanical gates that
  are deterministic, but am also open to embedding models that are AI. In
  certain circumstances, they can even be made deterministic :)". Add to
  25.27's survey: a small CPU-only embedding model run as a Bazel test
  (weights pinned by sha256 as a hermetic external; one inference thread;
  CPU feature dispatch pinned so SIMD width cannot change float sums
  between CI and lanes; int8-quantized or rounded embeddings; a margin
  band around the similarity threshold so scores near it are reported,
  not flapping; results checked against a golden of known pairs like the
  other gates). Its determinism is to be shown, not assumed: the same
  inputs give byte-identical scores across runs and across the CI and
  lane machines. Compare against the token/AST clone detectors the step
  already names, for recall on the repository's known duplicates and for
  run time. russ, 2026-10-21: an ARM runner would break float determinism;
  "Maybe we'd have to run it within qemu? ... if it's not too slow, then
  maybe ok?" GitHub's x86 runners already mix Intel and AMD SIMD, so the
  survey ranks: (1) integer-only inference (I-BERT style: int8 weights,
  int32 accumulation, integer GELU, softmax and LayerNorm), bit-identical
  on any CPU, with a test that the scalar and SIMD paths agree byte for
  byte; (2) strict scalar float (one thread, `-ffp-contract=off`, a fixed
  summation order, our own exp and tanh), reproducible but seconds per
  chunk; (3) QEMU TCG, deterministic but 10 to 50 times slower. Embed per
  source file as its own Bazel action, so caching by content re-embeds
  only changed files. Not a gate until byte-identical scores are shown on
  two different CPUs.
- Embedding steps russ agreed to (2026-10-21), queued after 25.27, reusing
  its deterministic embedding setup: (a) rule retrieval for reviews: embed
  each anchored rule and each changed hunk, pick the applicable rules per
  hunk, so decomposed reviews for small models are generated, not built
  by hand; (b) clustering `review-findings.tsv` to find recurring finding
  classes, the best candidates for new gates. Also agreed, lower: (c) the
  "rule is homed once" check catching paraphrased restatements; (d) stale
  comments flagged as a reviewer hint; (e) near-duplicate plan steps when
  the clerk adds one; (f) clustering CI failure output.
- Session cleanup: remove the trial worktrees afterwards: lane-6
  `/tmp/opencode/model-trial/t1-12.24`, lane-1
  `/tmp/opencode/model-trial/t1-25.52-slice2` and
  `/tmp/opencode/model-trial/wt/*`.
