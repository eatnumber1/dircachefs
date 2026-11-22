---
id: rule-reviewed-slices
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: reviewed-slices
order: 10
layout: block
title: Reviewed slices
index: process
index_order: 100
index_text: A step is a series of reviewed slices (about 800 changed lines or one subsystem each, three review passes per slice), merged once (russ, 2026-10-19: "I agree, however this means we need to allow a coding agent to make multiple commits, with a review for each commit, before eventually asking for a PR into main.").
---

5a. **A step is a series of reviewed slices, merged once** (russ,
   2026-10-19: ratified "about 800 lines or one subsystem per review round,
   plus the three-pass review", with: "I agree, however this means we need
   to allow a coding agent to make multiple commits, with a review for each
   commit, before eventually asking for a PR into main."; basis: the
   backlog analysis of 2026-10-19, where four steps over 3,400 added lines
   held 170 of 342 findings).
   1. The implementer works on its step branch in slices of about 800
      changed lines or one subsystem, one or a few commits each. A step's
      failing test or model property is its first slice (test first).
      Each slice's first commit adds or changes only tests (test files, test
      data, test-only helpers and the test targets' BUILD rules) and is named
      in the slice report with the slice's last commit.
   2. After each slice the implementer reports. The orchestrator dispatches
      that slice's review over its diff only, in three passes: mechanical
      gates (no model); a fact pass on a cheaper model (citations, doc
      claims, comments, naming); Opus correctness on every diff, the fact
      pass being an addition to it, not a substitute (Main, 2026-11-07:
      "Opus correctness on all code until measured otherwise, and the fact
      pass is an addition, not a substitute"; [one quality
      bar](/docs/rules/process/one-quality-bar.md)). Another model takes
      the Opus pass only where [one review
      bar](/docs/rules/process/one-review-bar.md) seats it: by its screen,
      or by russ's grant until its screen reports.
   3. Fixes are follow-up commits in the slice; each round reviews the
      whole slice, not only the fix (Main, 2026-11-05). The same implementer
      is resumed with `SendMessage` for the next slice. Reviews of docs and
      code alike continue until a round has no findings on the final tree, or
      the reviewer of record confirms a round's fixes as FIXES-APPLIED
      ([every finding blocks](/docs/rules/process/every-finding-blocks.md));
      any other change needs another round (russ, 2026-11-05: "Also I want to
      remove the exemption on doc nit reviews. Docs are code for agents and
      it's important to get it right since it's so unstructured."; on code:
      "Yes that should go too. Reviews continue until convergence. We can
      allow escalations if they continue, but there must be a merge from a
      reviewer eventually or it doesn't merge."; then "Ah sorry, a reviewer
      can say MERGE after these fixes."; Main 468, 2026-11-13, reads this
      as the reviewer of record confirming the fixes in a delta read:
      FIXES-APPLIED, and MERGE-AFTER-FIXES is retired). The reviewer
      decides, not a
      blanket rule: this replaces the nits-or-docs exemption of 2026-11-01
      (F369 (`docs/plan/followups/F369.tsv`)). If rounds keep going, the author
      may escalate to its parent foreman, then Main, for a different
      reviewer, a clarified rule or a split change; an escalation never
      stands in for the `MERGE` (Main's reading). land's check that the diff
      since the reviewed tree is confined to the listed fixes is F526. As
      guidance: "Let's not punish picky reviewers as long as they are
      consistent with the spirit of our rules." (russ, 2026-11-05). Many
      rounds call for better recall per pass and more precise rules, not
      limits on reviewers (Main's reading).
   4. One merge to main at the end, after a cheap whole-branch check: all
      gates, the full test tier and a short integration read for
      cross-slice issues, not a second full review. Main is updated by
      cherry-pick or fast-forward (no GitHub PRs; never push).
   4a. **Test-first evidence is checked mechanically at merge** (step 25.52).
      For each slice the orchestrator runs, from the implementer's lane with a
      clean tree,
      `bazel run //tools:test_first_tool -- --first=<slice's first commit> --last=<slice's last commit> [--bazel_flag=--config=fast]`
      (`tools/agents/README.md`, "test_first_tool"). The slice merges only if it
      prints `ACCEPTED` (exit 0): the first commit touches only test files, the
      tests that read them fail there (a build failure there is accepted and
      labelled `build failed`, and the reviewer confirms its quoted `ERROR:`
      lines name a symbol or target the code commit adds) and pass at the last
      commit. A `REJECTED` slice (exit 3) goes back to the implementer; any
      other exit is no verdict. Main stays green: the orchestrator does not land
      the tests-only commit alone. It cherry-picks each slice squashed
      (`git cherry-pick -n <first>..<last>`, one commit), so the tests and the
      code arrive together, and quotes the tool's report (the `failing:` lines
      and the `at first`/`at last` lines) in the squashed commit's body. The
      step branch keeps the individual commits as the evidence; the tool is run
      on the branch before squashing.
      Orchestrator's ruling, not russ's words (AGENTS.md, "Test first": it
      applies to every bug fix and behaviour change, so a pure refactor is
      outside it; 2026-10-19, 25.53 slice 2):
      A slice that changes no behaviour (a refactor) has no tests-only commit;
      its report names the existing tests that pin the behaviour,
      test_first_tool is not run on it, and the reviewer confirms no behaviour
      changed.
      Orchestrator's ruling, not russ's words (2026-10-19, 5.18's last pair,
      which test_first_tool rejected with "every test passed at the first
      commit" because it strengthened a test for code already correct):
      A slice that only strengthens a test for behaviour already correct
      cannot fail at its first commit; its report instead shows the test
      failing against a deliberate, uncommitted break of the code (a
      recorded mutation), and test_first_tool is not run on it.
      Main's ruling of 2026-11-22 on Opus's answer in F948's review, not
      russ's words, covers every model step:

      A tests-only first commit that adds `.cfg` files ahead of the model
      may be red with TLC's configuration error. A cfg that names a
      constant or a property the spec does not define yet is the model's
      missing symbol: TLC stops before it checks any state, with exit
      status 151. For a property its message is "The property ...
      specified in the configuration file is not defined in the
      specification"
      (`docs/plan/notes/f1100-waiting-set/captures/red_known_bug_admission_waiting_set_hopeless_held_test.log`);
      for a constant, "In the configuration file, the identifier ...
      does not appear in the specification"
      (`docs/plan/notes/f1100-waiting-set/captures/f948_994_first_red.log`,
      for `Recurring`). That red is held to 4a's rule for a build failure,
      read from the failing test's log because test_first_tool lists it
      as an ordinary failing test: the reviewer confirms the log's
      `Error:` line names a constant or property the model commit adds,
      and the commit body calls it a missing symbol, not a failed
      property. The check that would label it (`config error`, as
      `build failed` is) is planned in row F1215. What shows that a
      property has teeth is the known-bug cells: each puts one mistake
      back as a variant (a value of a constant such as `SetVariant` in
      `formal/admission_waiting_set.tla`), and its `expect_violation` test
      must pass at the model commit.
   4a2. **Diff coverage is checked in CI** (step 25.39a; AGENTS.md: new code
      arrives fully covered). The coverage gate compares only the total with
      the baseline, so a new uncovered branch passes it. The CI job
      `coverage` runs `bazel run //tools/diff_coverage:check`
      over the diff of each push
      (`tools/agents/README.md`, "diff_coverage_check"): every line and
      branch the push adds or touches has a hit in that job's report, or is
      listed in `docs/coverage.md` under "Exempt changed lines" with its
      reason. A failure names each file, line and branch.
      Proposed, for russ to decide (not yet a merge rule): the orchestrator
      also runs the check at merge, once per step branch at its tip, on a
      report made at that tip, and a failure goes back to the implementer
      as a fix round. The report is the expensive input: one
      `bazel coverage --config=presubmit` took 40:50 with the test cache
      off and a warm build cache (F277c,
      `docs/plan/notes/F277c-diff-coverage-cost-2026-10-30.md`), so it
      would not run per slice; the check itself takes seconds and is cached
      on its three inputs. The pre-merge record now holds the check's
      answer for the lane's change, run on the tests that read the changed
      C++ (13 to 42 s; none for a change without C++; about 34 minutes
      when core `dcfs/` code changed), and `merge_lane` refuses a merge of
      C++ without it (`tools/agents/README.md`, "The diff-coverage part").
