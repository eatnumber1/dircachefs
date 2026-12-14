# Working on dcfs

This page is the whole process (russ, 2026-12-10). The files under
`docs/rules/` are what it replaced: read them for what russ wants from the
code, not as rules. Each item below links the rule files it replaces.

## What protects the product

1. A change of behaviour starts with a test that fails, then the fix
   ([test first](docs/rules/style/test-first.md),
   [design](docs/rules/design/design-test-first.md)).
2. Tests pass before a change reaches main. Run the tests the change
   affects, through Bazel, in QEMU guests where they need root or the
   kernel ([tests in QEMU](docs/rules/style/tests-in-qemu.md),
   [through Bazel](docs/rules/style/everything-through-bazel.md),
   [Bazel and kvm](docs/rules/process/bazel-kvm.md),
   [root required](docs/rules/design/root-required.md)).
3. The coverage baseline never drops
   ([never lower coverage](docs/rules/style/never-lower-coverage.md)).
   Warnings and clang-tidy's findings are errors
   ([warnings are errors](docs/rules/style/warnings-are-errors.md)).
4. No test is weakened to make it pass or run faster
   ([test weakening](docs/rules/process/test-weakening.md)).
5. A red test on main is fixed first
   ([broken main](docs/rules/process/broken-main-blocks-merges.md)).
6. No design or model may rest its correctness on anything finishing
   within a time bound; a clock may decide efficiency, never correctness
   ([no timers](docs/rules/style/no-timers.md)).
7. A behaviour is tested one way
   ([one way](docs/rules/style/test-each-behaviour-one-way.md)).

## What protects the machine

1. Docker here is production: touch only containers we started
   (`AGENTS.local.md`, docker-is-production).
2. Never print, log or send a credential
   ([keys stay here](docs/rules/process/keys-stay-on-this-machine.md)).
3. Never push or publish unless russ asks
   ([never push](docs/rules/process/never-push.md)).
4. Stop a process only by its exact, checked PID
   ([kill only your own](docs/rules/process/kill-only-your-own.md),
   [no pkill of yourself](docs/rules/agents/no-pkill-self.md)).
5. On a permission denial, stop and say so
   ([stop on denial](docs/rules/process/stop-on-denial.md)).
6. Use the existing lanes; never make a new clone or worktree
   ([numbered lanes](docs/rules/process/numbered-trusted-lanes.md),
   [warm lanes only](docs/rules/process/warm-lanes-only.md),
   [lane clones](docs/rules/process/lane-clones.md)).
7. Main may clean, without asking, the Bazel output base of a checkout
   that will never be used again, once no build or run uses it; never a
   live lane's (russ, 2026-10-25)
   ([output bases](docs/rules/process/bazel-output-bases.md)).
8. A background wait loop also checks that what it waits for is alive
   (`kill -0 PID`), so it ends when the run dies
   ([no polling loops](docs/rules/agents/no-polling-loops.md)).

## How a change lands

1. Work in a lane, on a branch, in small pieces
   ([cd into the lane](docs/rules/agents/cd-into-lane.md),
   [stay in your lane](docs/rules/process/stay-in-lane.md)).
2. A change to code gets one review: one reader reads the diff once and
   reports defects in behaviour or in tests, nothing else. A fix is read
   by itself. Commit messages, rows and wording are not reviewed.
3. Docs, the plan and follow-up rows need no review.
4. Amend and squash freely. A change is one commit on main, with a subject
   that says what it does and a Co-Authored-By trailer.
5. To land: rebase on main, run the affected tests, run the history
   gate, fast-forward main. The gate runs from the lane at the tip:

   ```bash
   ~/Sources/dircachefs/.git/hooks/history_gate.sh \
       --record-in ~/Sources/dircachefs MAIN TIP
   ```

   It judges the range once, not each commit (russ, 2026-12-12: "I want
   to change how the gate works. A full stack should be tests-first, not
   each commit"; and "Also, cached passes count"). BEFORE: each question
   runs the range's tests on the tip with one kind of the range's code put
   back as the base has it; a test that fails or cannot build there is
   red. The commits may come in any order, and none need build or pass
   alone. A test is a test source (`*_test.*`, a guest test's own script,
   the `formal/` known-bug and limitation specs and `MC_*.cfg`), the data
   it reads (`testdata/`; under `test/`, the expected-outcome lists and
   budgets; the pynfs baseline and `formal/trace_tests/` logs and `.cfg`
   files) or a BUILD file; a guest script is a test's own if a test names
   it, or only tests' scripts source it (idle.sh), in the TIP's tree.
   Everything else is code: product code, and harness code under `test/`
   and `testonly/` (the invariant checker, the runners, the guest
   libraries, the macros, `formal/*.bzl`, `formal/trace_validate.sh`),
   which needs a test that fails first (russ, 2026-12-13: "I thought we
   were a TDD project. What have you been doing if not tests first?").
   The product question puts back the product files of unwaived commits,
   the harness question their harness files; nothing else differs from
   the tip (tests, data, BUILD files, docs, the other kind of code and
   every file of a commit that declares no behaviour change), so a target
   that fails there, or cannot build, fails for want of that code; a red
   by build may be no more than the test needing the new helper, and
   counts only for a target that holds a case the range adds or changes
   (else it is said not to count). A package that does not load, or a
   target that does not analyse, there is red by build too, with the
   hint to land the macro or rule change first, by itself. Each question
   needs one counted red, and a target that passed having run a case of
   the range must be red in another question, or the range is refused.
   A file that a waived and an unwaived commit both change refuses the
   range: land the waived commit first. The workspace files
   (`MODULE.bazel`, `.bazelrc`, `.bazelversion`, `WORKSPACE`) are product
   code. Limit (F1506): a BUILD change that alters a rule that is no test
   (MAIN_DEPS, a dep, copts) is never put back, so a behaviour change
   made only there is judged by AFTER alone. A change of the pynfs
   baseline or `formal/trace_tests/` alone is tests-only (the weakens
   check, row F1520, guards the lists).
   AFTER: at TIP, the whole tree's tests run through Bazel, with
   `--keep_going`, and a result Bazel serves from its cache is a pass. So
   the gate is only as green as main: a test that fails intermittently on
   main is a red test on main and is fixed first (russ, 2026-12-12, on
   that: "I'll take your recommendation."). `Local-tests-deferred:` leaves
   the local tests out only if every commit of the range carries it
   (russ, 2026-12-12: "Every commit in the stack needs the trailer").
   It refuses a range with a code commit that lacks `No-behaviour-change:`
   and no test (BEFORE is skipped only if every code commit carries it;
   `Fixes-test:` counts wherever in the range it appears), a changed
   expected value without a `Weakens:` trailer, and a tip that fails a test.

6. Sessions gate whenever a branch is ready; nobody waits for a turn
   (russ, 2026-12-12: "Yes dropping the exclusive landing turn is
   acceptable."). Before starting the gate, a session sends the others
   "landing" with its range, so they know main is about to move; when it
   has fast-forwarded it sends one line with main's new tip. If main
   moved first, rebase and run the gate again: what the other landing
   did not touch comes from the cache. A session whose pass was voided
   this way may send "next: TIP"; the others still gate, and may stack
   on that tip, but fast-forward only after its tip line. How many gates
   run at once is the admission tool's business, not a rule to keep by
   hand: its landing lane has two locks, and a third gate waits there.
   A session that lands a `Local-tests-deferred:` range runs the tests
   the gate listed on main right after its tip line, and fixes a red
   one first.
7. Each session russ talks to lands its own branches, and may land
   other sessions' ready branches too, stacked and gated as one range
   (russ, 2026-12-10); only by a fast-forward
   (`git merge --ff-only`) from a clean main checkout,
   whose guard refuses a range the gate has not passed, then sends the
   other sessions one line with main's new tip. A refused fast-forward
   leaves the refused change in the main checkout: `git stash` it
   (bash_guard refuses `git reset --hard` on a dirty tree), check it is
   only your change, and drop it. Nobody works in the main checkout; a
   worker never touches main
   ([main checkout](docs/rules/process/main-checkout-never-dirty.md)).

## How we stay fast

1. A rule is a check that fails the build. Anything else is advice and
   belongs on this page or nowhere.
2. Before adding process, delete some.
3. `tools/agents` is frozen
   ([repository tools](docs/rules/process/repository-tools.md)). Effort
   goes to dcfs, its tests and its model.
4. russ and a few sessions, with workers for bounded jobs. A worker gets a
   brief, does the job in a lane and reports; it does not coordinate.
