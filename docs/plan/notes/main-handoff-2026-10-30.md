# Main handoff, 2026-10-30 23:25Z

Read first, then the tail of ~/.cache/dcfs/main-state-2026-10-27-0110.md (the
running log; append only, with `date`-based times).

Two new standing items, from russ, 2026-10-30:
- **Project knowledge lives in the repo** ("someone else can check out the repo
  and pick up work"). Main's memories are being migrated into the repo (see "In
  flight"). Read memory `russ-project-philosophy`, then the draft
  ~/.cache/dcfs/drafts/philosophy.md (to become docs/philosophy.md).
- **Hold altitude.** Design from intent. The model is the design. Every incident
  goes into a model. Argue from computer science, not convention. The closure
  covers ALL software (dcfs, SQLite, the kernel); a simplification is a stated
  resource bound, never "it's the kernel".

## State of main

- **main** is at 9d198cf2. The red list is EMPTY. Inodes are at 58%. Load is
  fine under the one-heavy-job rule.
- **Merged today:**
  - F306 (model slice 2), F277 (the pre-merge record gate: presubmit //... only,
    the evidence Check, per-merge diff coverage, the exec-loop guard), F298 (the
    large-tier listing fix plus the large-tier record gate, with DCFS_CI_KVM=1
    in the printed command), F289-T and F289-C (the lane-rootfs cache: model,
    then trace spec, then code with real-trace validation), P2-L (the lane
    containment model plus its trace spec), and P7-1 (the component-to-model
    registry, tools/repo_shape_models.txt, with honest gaps: foreman_session,
    premerge, test_first, the allocator's traces).
  - Docs: problems.md plus fired triggers, the regime note with its revision-1
    section, the design-from-intent clauses (the model is the design; intent
    liveness under an environment from incident history), fail-no-answer.md
    (F80), the TLC speed-up note (19fce979), the doc-drift fixes, 9 follow-up
    rows closed, and hygiene correction rows.
- **Large tier:** a real 58/58 at 9738aef0, recorded in large_tier_manual.txt.
  CI's full job was empty from 10-23 to 10-30 (F299, now fixed by F298);
  large_tier_passes.txt was checked and has only real entries.
- **CI:** russ pushed 9738aef0. Everything was green except diff coverage: the
  164 uncovered F207 lines, which F207-cov fixes; it's held.

## Active problems (docs/plan/problems.md)

P1 (verified main), P2 (agents in lanes), P3 (one foreman), P5 is "next", and
**P7 (models checked against code) is ACTIVE**. P4's escape recording rides
inside P1.

## Foremen

- **foreman-5** (lane-9, Claude Sonnet; queue file
  ~/.cache/dcfs/foreman-5.session.json; brief
  ~/.cache/dcfs/foreman-prompts/foreman-5-after-reset-1030.md). It uses
  worktrees lane-9.m3 and lane-9.gm. ORDER:
  1. F311: the gate signal fix (running; on main).
  2. **F313**: the diff-coverage entry point
     `bazel run //tools/diff_coverage:check -- --base=REV`, writing NOTHING into
     the source tree. It's on the CRITICAL PATH: the gate's in-tree write blocks
     every lane-2 C++ merge.
  3. The rebase of F237c/d with F309 (the gate model).
  4. Gate every Bazel client (test_first.cc:329, test.sh:146,200), plus a
     repo_shape check against plain bazel.
  5. Delete DCFS_BAZEL_GATE (F214).
  6. F312: F277's listed-count bound, against narrowing user.bazelrc flags.
  7. The stale-base fix: the gate resolves its base fresh. In lane-14,
     origin/main was stale, so the range swept in F207.
  8. F308: model in-tree writes and stale-range evidence.
  9. Escape recording: the merge record plus a required "model coverage" field;
     backfill today's 7 incidents.
  10. The worktree lifecycle: expunge before removal; F55/F162's dead scratchpad
      default; find what runs Bazel in the main checkout (a 600k-inode output
      base); an inode alarm.
  11. Then 4b (the review packet against the agy tests), lanes, and the regime.
- **foreman-7** (lane-2, Claude Sonnet; queue file
  ~/.cache/dcfs/foreman-7.session.json; brief foreman-prompts/foreman-7.md;
  started 2026-10-30; P2 owner).
  - **Held for F313:** image slice 3 (step-I3 0b5b5c1c: the pinned Bazel runs in
    the sandbox; all green except the coverage part) and F207-cov (the 164 lines
    covered or deleted; its after count needs F313).
  - **Now:** dash plus C.UTF-8 in the lane set; then the containment model
    additions (the repo-cache read-only bind, a no-network known bug, the gate
    slots bind).
  - **Rulings:** check the production lane's loopback (bwrap --unshare-net) and
    fix it in the launcher; NO network in lanes (a seeded repository cache bound
    read-only, the lockfile in error mode). Then the nested-Bazel
    lane_acceptance check, the CLIs, and the launcher wrap (foreman-5).
- **foreman-6** (lane-14, Claude Haiku: merges, clerk, Yubaba; queue file
  foreman-6.session.json).
  - **Queued:** the F307 merge (model slice 3: run all 222 cells first); the
    memory-migration classification (Sonnet, read-only; table to
    lane-14/.review/memory-migration/table.md; Main reviews it before writing);
    the closure survey dispatches (below); the P5 rule-budget prep on Yubaba (4
    chunks; 2 done; report .review/p5-rule-budget/report.md).
  - **Its long turns block its queue** (the session lock). When it's mid-turn,
    send it direct messages via SendMessage to its current lane-14-xx name
    (ListAgents).
- **foreman-2** (Sol): idle. Sol's week is at 97% until Nov 4. The Apalache
  survey goes to Yubaba once F142 lands, or to agy.

## Decisions russ made today (all recorded or in flight)

- **The gate:** (e)+Check is the target. confirm plus sticky are adopted (F307).
  `twice` is NOT adopted: russ wants first to see the tests that can't be made
  deterministic. The survey is
  ~/.cache/dcfs/drafts/nondeterministic-tests-survey-2026-10-30.md: stress
  (fsstress -p) and parallel xfstests can't be made deterministic;
  nfs_backing_test flips, unexplained; 21 can be made deterministic.
- **The closure-first plan for nondeterministic tests:** finish F189
  (completeness, a blind catalogue, the mutation gate); catalogue the xfstests;
  classify each residual as MODEL / SYSTEMATIC-TCG / IRREDUCIBLE; a survey of
  TCG determinism and schedule control; code-level checking (compositional BMC,
  k-induction, abstract interpretation); and **LKL/UML for analyzers crossing
  the syscall boundary** (russ wants this: closure over all software).
- **Approved:**
  - make the 21 deterministic;
  - fix the time bombs: sbom_test's date on 2027-01-06, and
    trace_recorder_test.cc:199's unseeded BitGen;
  - investigate nfs_backing_test as a possible dcfs race;
  - move the ~50 short guest tests into presubmit (slice 6, F304, after
    measuring them 4 at a time);
  - coverage on core-dcfs merges = "run" (revisit when the verifier exists);
  - the Bazel gate decoupled from the lane cap (the lane cap stays until the
    lanes land);
  - the worktree lifecycle;
  - the incident "model coverage" field;
  - the P7 registry;
  - the paused lanes' output bases cleared (done).
- **Regime:** the maximum stale age is REMOVED; descriptive names only; the
  bound is the maximum unverified changes (16) of UNKNOWN changes per test.

## Open for russ

- Edit the philosophy draft before it's committed
  (~/.cache/dcfs/drafts/philosophy.md).
- Later: the `twice` decision, after the closure work and the kill matrix (q).

## Watch

- F311, then F313 lands, then tell foreman-7 (foreman-5 does), then I3 and
  F207-cov rebase and merge.
- The memory-migration table: review it, then approve it (keep the rule count
  down).
- Inodes and load at every heartbeat (`df -i`, `uptime`). Upload the dashboard
  when the hook asks (skill dcfs-dashboard-upload).
- Pending dispatch: the Apalache survey (brief
  ~/.cache/dcfs/foreman-prompts/apalache-survey-1030.md) once F142 (read-only
  webfetch) lands; F142 is in foreman-5's queue after F306.
- The heartbeat cron 508b1f57 (session-only) expires ~11-04; recreate it then.
- Per russ's directive, this handoff should also go into the repo
  (docs/plan/notes/) through the clerk.
