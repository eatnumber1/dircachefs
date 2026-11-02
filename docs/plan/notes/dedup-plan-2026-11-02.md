# Dedup effort: what each row needs and in what order (2026-11-02)

By Milner (foreman-12) for Main. A plan, before any code.

## Update (Main, 2026-11-02): the engines are mine

No other foreman owns the AST and IR engines, so they are dedup tooling:
F427 (IR engine, first: llvm-sim ships in the pinned toolchain) and F428 (AST
engine, needs F85's clang headers). Step 3 below is therefore F427, not a
wait; F57 follows it. Step (a) is listed as conditional on a new measurement.

## Finding (original): F57 and F132 were blocked, F23 was not

Neither engine is on main: `tools/` has no 25.27a (AST) or 25.27a-IR code, and
F57's trigger is "both on main"; F132's is "25.27a-IR dispatched". F61 puts
25.27a-IR first (llvm-sim, `IRSimilarityIdentifier`, ships in the pinned
toolchain). So now only F23 and the survey halves of F132 can run.

## Order

1. **F23, now, docs only.** Turn russ's agreed steps into 25.27 sub-entries in
   `docs/plan/phases/25-style-convergence.md`: 25.27-det (the deterministic
   embedding gate: its determinism proof below), then (a) rule retrieval per
   hunk, (b) clustering `review-findings.tsv`, (c) paraphrased "homed once"
   restatements, (d) stale comments, (e) near-duplicate plan steps, (f) CI
   failure clustering. (a) and (b) are first (russ, 2026-10-21); (c)-(f) are
   lower. Each entry keeps the margin the benchmark set (use a: recall@30 up
   10 points; the best model gave +7.3, so (a) needs the model to improve or
   the margin to be reopened by russ) and states "no runtime without a
   measured win" (F65). Model: a free or Yubaba worker drafts; I review.
2. **F132 survey, now, no code.** Read IR2Vec, ProGraML and Inst2Vec papers
   and repos: licence, maintenance, LLVM 22 support, Bazel build, F115 one
   copy per library, determinism (does inference use float, threads, random
   seeds). Output: a cited note. Fact-checked by a cheaper model
   (`dcfs-fact-checker` rules). Free or Yubaba pick.
3. **Wait for 25.27a-IR on main** (Tooling/clang owner). Then:
4. **F57 and F132 measurement, one harness.** Restore the benchmark branch
   (`report.md`, "Restoring the model runs"; tip `ae0816b1`), reuse
   `tools/embeddings/cpp_funcs.py`, `data/use0_families.tsv` and
   `data/use0_adjudication.tsv`. Candidates: llvm-sim pairs, the AST engine's
   pairs, 3 text models (granite-30m, unixcoder-base, bge-small), then the
   IR models that survive step 2. Verdict: precision@20 >= 50% on pairs both
   engines miss (the survey's margin). Pairs not in the labels are shown to
   a person, never counted right.
5. Only if a model wins: the deterministic embedding gate (below).

## Quota

Steps 1-2 draw free or Yubaba models (`model_chain.py pick survey` answers
`yubaba/qwen3.8-27b#medium` today; opencode-go and openai are paused). No
Max. Step 4's embedding runs are CPU (the benchmark took about 2.5 hours on
8 loaded cores) through the Bazel gate: no model quota. Labelling new
unlabelled pairs is the only model-quota cost, routed by `pick`.

## What is deterministic and how it is shown

The engines (AST hashing, llvm-sim) are deterministic by construction. A
model is not a gate until byte-identical scores are shown on two different
CPUs (russ, 2026-10-21). In russ's ranking: (1) integer-only inference
(int8 weights, int32 accumulation, integer GELU, softmax, LayerNorm), (2)
strict scalar float (one thread, `-ffp-contract=off`, fixed summation order,
own exp/tanh), (3) QEMU TCG. Proof, as a Bazel test in a QEMU guest:
embed a golden set of functions on (a) the host, (b) a guest with
`-cpu` models of Intel and AMD with different SIMD (e.g. Skylake-Server
and EPYC) and (c) a TCG guest, 3 runs each; the test compares sha256 of the
raw score bytes and fails on any difference. For (1), also scalar versus
SIMD byte-for-byte. Real second hardware (an ARM or other-vendor machine) is
the final evidence; QEMU CPU models are evidence, not proof, and the note
will say so. Weights are pinned by sha256 as hermetic externals; a margin
band around the threshold reports near scores rather than flapping.

## Questions for Main

- Start F23 and the F132 survey now, though the rows say "after 11-06"?
  (Main launched me early; I assume yes.)
- F23's step (a) already failed its margin once; list it as "conditional on a
  new measurement" rather than queued?

## Update 2026-11-02: upstream deleted llvm-sim (russ via Main)

Verified from the primary source. llvm-project commit
`1cf3b70dab75e05516d97ce3d71d7a7495c7fcad` (PR #211971, "[IPO] Remove IR
Outliner", merged 2026-07-31, Sam Elliott) removed the IROutliner pass, the
IRSimilarity analysis and the `llvm-sim` executable: "The IR Outliner has
major bugs and no active maintainer, and is disabled by default. The new LLVM
Policy states the pass should be removed." Discussion: "IR Outliner
Status/Interest" on discourse.llvm.org. `release/22.x` (our 22.1.8) and
`release/23.x` (branched 2026-07-14) still ship all three; the first release
without them will be 24.x, not yet branched. `llvm-ir2vec` and `IR2Vec.cpp`
are alive on main (commits to 2026-10-31); no deprecation notice found.
Evidence: `llvmsim-verify/report.md` of the agy job, and `gh api` on the
commit and the release/23.x tree.

F427 therefore ends on our own matcher: slice 3 replaces the `llvm-sim` call
in `tools/dedup/ir_dups` with a suffix-array search for maximal repeated
regions over normalized textual IR (opcode and abstracted operand types), in
C++ or the repository's existing tool language, with no LLVM library. The
compile-to-IR, `llvm-link`, range-to-function and group-collapsing parts of
slices 1 and 2 stay. Slice 2 landed on `llvm-sim` because 22.1.8 still ships
it; it is not a base for anything after 22.x.
