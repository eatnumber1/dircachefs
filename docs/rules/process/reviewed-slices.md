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
index_text: A step is a series of reviewed slices (about 800 changed lines or one subsystem each, three review passes per slice), merged once (russ, 2026-10-19: "I agree, however this means we need to allow a coding agent to make multiple commits, with a review for each commit, before eventually asking for a PR into main."); once review starts, fixes go on top as new commits and history is not rewritten (russ, 2026-11-27: "No rewriting history once review starts: fixes go on top as new commits"), save a message reword in three cases: a history check demands it, a conflict-resolving rebase has made the message false, or a tool that reads the message would act wrongly, and a split of a commit into its tests and its code when test_first_tool refuses a reviewed branch; a rebase that keeps the patch is not a rewrite (Main's rulings, 2026-11-27 and 2026-12-01, rows F1250, F1253 and F1294; in part Church's reading, see 3a).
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
      data, test-only helpers and the test targets' BUILD rules; the evidence
      that may ride with them is in
      [test first](/docs/rules/style/test-first.md)) and is named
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
   3a. **Once review starts, history is not rewritten: fixes go on top**
      (russ, 2026-11-27: "No rewriting history once review starts: fixes
      go on top as new commits" and "One test capture per change", agreeing
      to two of Main's three proposals; he declined the third, to stop
      reviewing fix commits' messages (Main's account: because their truth
      matters); row F1250). From the
      start of a change's first review round, no commit of the change is
      amended, squashed, reordered or rebuilt (no `git commit --amend`,
      `git rebase -i`, reset and recommit). Each round's fixes are new
      commits on top, each with a body that says what it changes and why,
      like any other commit ([commit
      subject](/docs/rules/style/commit-subject.md), [no round
      narration](/docs/rules/style/no-round-narration.md)). Why (Main's
      measurement from the dispatch ledger, 2026-11-27): review seats on the
      nine changes then in flight cost about 7 to 11 million tokens per
      round each between 00:00 PST and the time of the measurement on
      2026-11-27, and each round found more in commit messages, notes and
      captures, much of it made again: rebuilt histories (stale hashes,
      bodies that lost their why) and a capture per round.
      The rest of 3a is not russ's words. Its timing (each change from its
      next round, changes already in review included; past rounds stand),
      the reword a history check demands, the rebase that keeps the patch
      (Main's "keeps every patch", read as the change's whole patch, which
      `--rebased-from` compares) are Main's rulings of 2026-11-27, recorded
      in row F1250. The reword after a
      conflict-resolving rebase and the fix on top of a message found false
      are Main's rulings of 2026-11-27, recorded in row F1253; that the fix
      commit lands beside the false message, as the correction on `main`,
      is Main's ruling of 2026-11-28, recorded in row F1253 too. That a
      style-only fault in a reviewed commit's message stands is Main's
      ruling of 2026-11-28, recorded in row F1275. That a message a tool
      would act wrongly on may be reworded, and that a commit may be split
      when `test_first_tool` refuses a reviewed branch, are Main's rulings
      of 2026-12-01, recorded in row F1294; the split's keep-ref path, the
      hashes it rebuilds, the FIXES-APPLIED it ends and the test-first
      bullet's clause for a split are the author's reading (Church's,
      2026-12-01); that its red capture goes in a commit on top, carried by
      the new tests-only commit's one failing capture, and that F1251
      accepts a tip descended from the split, were also the author's
      reading, which Main confirmed the same day (row F1294). The
      test-first bullet, the keep refs under `refs/keep/<branch>/`, the
      hashes of commits a reword rebuilds, which verdicts carry and the
      empty commit are the author's reading (Church's, 2026-11-27), which
      Main asked the rule to give.
      - Test first is met by the first round's history, the one judged:
        its slice's tests-only first commit is what `test_first_tool` and
        4a read, and fixes on top do not move it; after a split (below),
        it is met by the split's tests-only commit, which the tool then
        reads. A fix that needs a new
        failing test adds a tests-only commit and then the fix commit, both
        on top, and the fix commit's message quotes the failure, as [test
        first](/docs/rules/style/test-first.md) asks, and names the path of
        its capture, which is the one [evidence from
        captures](/docs/rules/process/evidence-from-captures.md) allows for
        that tests-only commit.
      - A rebase onto a newer `main` that keeps the change's patch is not a
        rewrite: the patch is unchanged. Once the old tip's tree may merge,
        `review_verdict.py record --rebased-from` carries its verdicts to
        the new tip, checked by `git patch-id --verbatim` of the two changes
        (`tools/agents/README.md`, "review_verdict"); before then, in the
        middle of a review, the review continues on the rebased tip. A
        rebase that has to change the patch (a conflict resolved) is
        allowed, since the merge needs it, and its new tree is reviewed.
      - One rewrite is allowed: a reword of a commit message with the tree
        unchanged, in three cases only: when a history check
        (`.github/ci/commit_subjects.sh`, `weakens_tool` or
        `test_first_tool`) demands it (Main's ruling of 2026-11-27, row
        F1250); when a conflict-resolving rebase has made the message false
        (Main's ruling of 2026-11-27, row F1253, which follows russ's
        reason for keeping fix messages reviewed: their truth matters); and
        when a tool reads the message and it would make that tool act
        wrongly (Main's ruling of 2026-12-01, row F1294), since a fix on top
        cannot reach what the tool reads. The case that prompted the third:
        a rows commit whose subject starts `24.8:`, which
        `tools/agents/followups.py` reads as step 24.8 (`step_of_subject`),
        so it would fire the rows waiting on `merged:24.8` before the step
        merges. No tracked text cites the hash of a
        reworded commit or of any commit it rebuilds, and the rebuilt
        commits' old hashes are kept under `refs/keep/<branch>/`. The trees
        are the same, so MERGE verdicts, recorded by tree, carry. A standing
        FIXES-APPLIED, the verdict `tools/agents/review_verdict.py` records
        as NITS-FIXED, carries while its reviewed commit stays an ancestor
        of the commit judged (`nits_fixed_problem`); a reword that rebuilds
        that commit or one of its ancestors ends it, and the reviewer of
        record confirms the fixes again.
      - A second rewrite is allowed: when `test_first_tool`, the history
        check foreman runs after each round (`tools/agents/README.md`,
        "History check") and the orchestrator runs before merge (4a),
        refuses a reviewed branch, a commit may be split
        into a tests-only commit followed by the code, with a real red
        capture of the tests-only commit, the tip's tree unchanged and the
        old tip kept in a keep ref; verdicts recorded by tree then carry
        (Main's ruling of 2026-12-01, row F1294). The split itself adds no
        file, so its tip's tree is the old tip's. The red capture is
        committed after it, in a commit on top, and is the one failing
        capture [evidence from
        captures](/docs/rules/process/evidence-from-captures.md) allows the
        new tests-only commit, and no earlier capture is deleted to make
        room for it (Main's ruling of 2026-12-01, row F1332: "Never delete
        evidence to satisfy a count"). The keep ref is under
        `refs/keep/<branch>/`, and, as after a reword, no tracked text but
        the captures and the note and row lines named below cites the hash
        of a commit the split rebuilds, and a standing
        FIXES-APPLIED on a rebuilt commit ends
        (the author's reading, Church's, 2026-12-01). A capture (a file
        under a `captures/` directory) keeps its name, header and body as
        the run made them, so it keeps the commit and tree the run was
        made on, which the keep ref holds; the split never edits or renames
        a capture ([evidence from
        captures](/docs/rules/process/evidence-from-captures.md): made by
        `tee`, never by hand). A capture, and a line of a note (a file
        under `docs/plan/notes/`) or a follow-up row
        (`docs/plan/followups/`) that names a capture's kept commit beside
        its rebuilt one on that same line, are the only tracked text that
        may cite a commit the split rebuilds. Evidence binds to the tree,
        not to the commit hash: a capture whose header records a tree (the
        tree on its `code:` line, or a `tree:` line) that is a prefix of
        the tree of a commit at the new tip stands as that commit's
        evidence, and the note or row that cites it says so, naming the
        kept commit and the rebuilt one on one line. A capture whose
        recorded tree is no commit's at the new tip, such as the red run of
        a tests-only commit the split made, a capture that records no tree,
        and a capture whose header records edits on top of its tree
        (`tree: X plus:`) match no commit and are run again with `tee` at
        the new commit. A capture run again stands in for the one it
        replaces in [evidence from
        captures](/docs/rules/process/evidence-from-captures.md)' counts
        of failing captures and of passing ones, and the old one stays. A
        passing capture whose tests are all ones land's presubmit runs is
        not run again; the note or row says land's presubmit shows those
        tests pass. The split's own
        tip keeps the old tip's tree; the captures run again and the edits
        to notes and rows are committed on top, as the red capture is, so
        the branch's tip then differs from the old tip only in them, never
        in production or test code (Main's ruling of 2026-12-07 on row
        F1348, as Main amended it three times the same day, row F1407).
      - A finding that an earlier commit's message is false, where no
        history check demands a reword, no rebase made it false and no tool
        would act wrongly on it, is
        fixed on top: the next fix commit's body names the commit by its
        subject and states the correction (an empty commit,
        `git commit --allow-empty`, when the round has no other fix). The
        correction lands beside the false message: `tools/agents:land`
        merges the branch with `git merge --ff-only` and never squashes
        (`tools/agents/merge_lane.py:merge_lane`), and no slice is squashed
        before land (4a), so both commits reach `main`, and the fix commit
        is where `main` states the truth (Main's ruling, 2026-11-28, not
        russ's words: it keeps "fixes go on top" without a rebuild and is
        true of what land does).
      - A style-only fault in the message of a reviewed commit, one no
        history check refuses, that states nothing false and that no tool
        would act wrongly on (row F1294), stands; the commits after it
        follow the rule (Main's ruling, 2026-11-28, not russ's words; row
        F1275).
      A check is row F1251 of `docs/plan/followups/`: each round's tip
      descends from the last recorded tip, or carries by `--rebased-from`,
      or is a reword (each commit's tree unchanged and in its place, the
      old commits under `refs/keep/<branch>/`), or is a split (the tip's
      tree unchanged, one old commit replaced by a tests-only commit and
      the code, the old tip under `refs/keep/<branch>/`, or descends from
      such a split, as a tip with its red capture on top does), or is a
      rebase onto a newer `main` (its merge base with `main` newer than the
      last recorded tip's, the pre-rebase tip kept under
      `refs/keep/<branch>/` or passed explicitly, as F1251 decides, and
      each commit's patch unchanged and in its place: a commit whose patch
      matches an old commit's in another place is a reorder and is
      refused, and one whose patch matches no old commit's, as a resolved
      conflict leaves it, is named; an empty commit, which has no patch,
      matches by being empty in its place); and no line the change adds
      cites a hash (seven to forty hex digits) of an old commit that a
      reword or split the check accepted rebuilt, the old commits it
      compared, except, for the commits a split rebuilt, in a capture (a
      file under a `captures/` directory: its name, header and body) and
      in a line of a file under `docs/plan/notes/` or
      `docs/plan/followups/` that names a capture's kept
      commit beside its rebuilt one (row F1407). Citing other commits kept under
      `refs/keep/<branch>/`, such as a mutant or a red that a note cites,
      or a rebase's old hashes, is allowed. Until it lands, and for the
      commits it names, reviewers enforce 3a; a reorder that also changes
      the patches looks like resolved conflicts and is only named.
   4. One merge to main at the end, after a cheap whole-branch check: all
      gates, the full test tier and a short integration read for
      cross-slice issues, not a second full review. Main is updated by
      fast-forward (no GitHub PRs; never push).
   4a. **Test-first evidence is checked mechanically at merge** (step 25.52).
      For each slice the orchestrator runs, from the implementer's lane with a
      clean tree,
      `bazel run //tools:test_first_tool -- --first=<slice's first commit> --last=<slice's last commit> [--bazel_flag=--config=fast]`
      (`tools/agents/README.md`, "test_first_tool"). The slice merges only
      if it prints `ACCEPTED` (exit 0): the first commit touches only test
      files and the evidence [test first](/docs/rules/style/test-first.md)
      allows, the tests that read those test files fail there (a build
      failure there is accepted and labelled `build failed`, and the
      reviewer confirms its quoted `ERROR:` lines name a symbol or target
      the code commit adds) and pass at the last commit. A `REJECTED`
      slice (exit 3) goes back to the implementer; any
      other exit is no verdict. `tools/agents:land` fast-forwards `main`
      over each slice's commits as reviewed, never squashing or
      cherry-picking them (`tools/agents/merge_lane.py:merge_lane`), and
      the test-first evidence lives on the branch's commits (Main's
      direction of 2026-11-28, row F1253, not russ's words, given as a
      correction to what land does; it replaces the per-slice squash of
      step 25.52 and the report that squash quoted).
      Church's reading of that direction (2026-11-28, not russ's words):
      - The orchestrator squashes no slice in the lane, so the tests and
        the code arrive in the same land.
      - Main stays green at its tip: land fast-forwards only to a tip whose
        tree has a passing pre-merge record (`tools/agents/README.md`, "The
        pre-merge record"), which runs the small and medium tests
        (`.bazelrc`, `test:presubmit`). A slice's tests-only first commit
        that `test_first_tool` runs on is in `main`'s history but not its
        tip: that slice lands only once its `ACCEPTED` report (above) shows
        its tests passing at a later commit, and the record also refuses
        that commit when its failing tests are small or medium. A slice that
        only strengthens a test (below) may end at its tests-only commit,
        which passes.
      - The evidence is two commits, which `main` then holds: the
        tests-only first commit, and the code commit's message, which
        quotes the failure as [test first](/docs/rules/style/test-first.md)
        asks. The tool's own output is quoted in no commit; the tool is run
        on the branch before land.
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
      back as a variant (a value of a constant such as `Variant` in
      `formal/admission_one_slot.tla`), and its `expect_violation` test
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
