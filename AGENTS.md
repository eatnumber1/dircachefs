# Working on dcfs

This page is the whole process (russ, 2026-12-10). The files under
`docs/rules/` are what it replaced: read them for what russ wants from the
code, not as rules. Each item below links the rule files it replaces.
[When each rule applies](docs/rules/when.md) finds the ones a task needs.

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
   Deleting a test or check, or narrowing it to fewer builds, needs no
   ruling from russ when its `Weakens:` line names the check that
   subsumes it and shows one of: the same verdict by construction (the
   remaining check runs the same code on the same inputs at least as
   often in the gate); the same verdict by measurement (every run on
   record agrees, and a deliberate break the removed check catches is
   caught by the remaining one too); or its subject deleted in the same
   range. Integration judges it. russ is asked when the check is not
   fully subsumed, when it is the last check of its kind (of a build, a file
   system, a kernel or a tool), or when product behaviour goes (russ,
   2026-12-20: "Adopt as written").
   A test that a landing no longer runs, a night-only one too, is waived
   only by one of three reasons, which the gate checks: `moved to //x` or
   `subsumed by //x`, `subject deleted: PATH`, or `russ DATE: "his words"`
   (russ, 2026-12-24: "Yes please").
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
3. Only Integration, the role called Main until russ renamed it on
   2026-12-26, pushes and publishes (russ, 2026-12-22); it pushes `main`
   to `origin`, by fast-forward only, and any other branch, never by force
   (russ, 2026-12-26: "yes, Integration can push any branch"). A cloud thread
   pushes its own `claude/` branches, nothing else; Integration fetches and
   lands them (russ, 2026-12-26: "Yes, branches only")
   ([who pushes](docs/rules/process/never-push.md)).
4. Stop a process only by its exact, checked PID
   ([kill only your own](docs/rules/process/kill-only-your-own.md),
   [no pkill of yourself](docs/rules/agents/no-pkill-self.md)).
5. Use the existing lanes; never make a new clone or worktree
   ([numbered lanes](docs/rules/process/numbered-trusted-lanes.md),
   [warm lanes only](docs/rules/process/warm-lanes-only.md),
   [lane clones](docs/rules/process/lane-clones.md)).
6. Integration may clean, without asking, the Bazel output base of a
   checkout that will never be used again, once no build or run uses it;
   never a live lane's (russ, 2026-10-25)
   ([output bases](docs/rules/process/bazel-output-bases.md)).
7. A background wait loop also checks that what it waits for is alive
   (`kill -0 PID`), so it ends when the run dies
   ([no polling loops](docs/rules/agents/no-polling-loops.md)).

## How a change lands

1. Work in a lane, on a branch, in small pieces
   ([cd into the lane](docs/rules/agents/cd-into-lane.md),
   [stay in your lane](docs/rules/process/stay-in-lane.md)).
2. A change to code gets one review: one reader reads the diff once and
   reports defects in behaviour or in tests, nothing else; the reader also
   checks that each behaviour change has a test that fails without it. A
   fix is read by itself. Commit messages, rows and wording are not reviewed.
3. Docs, the plan and follow-up rows need no review.
4. Amend and squash freely. A change is one commit on main, with a subject
   that says what it does and a Co-Authored-By trailer.
5. To land: rebase on main, run the affected tests, run the history
   gate, fast-forward main. The gate runs from the lane at the tip:

   ```bash
   ~/Sources/dircachefs/.git/hooks/history_gate \
       --record-in ~/Sources/dircachefs MAIN TIP
   ```

   It judges the range once, not each commit (russ, 2026-12-12: "I want
   to change how the gate works. A full stack should be tests-first, not
   each commit"; and "Also, cached passes count"). It runs the range
   checks, whose refusals say what to do, then every test of the tree at
   TIP through Bazel, with `--keep_going`; a result Bazel serves from its
   cache is a pass. So the gate is only as green as main: a test that
   fails intermittently on main is a red test on main and is fixed first
   (russ, 2026-12-12, on that: "I'll take your recommendation.").
   The gate does not prove test-first: that is the
   one review's question (item 2), by russ's ruling (2026-12-14, asked "What
   should happen to the test-first proof?", chose "Delete it now": "Remove
   the test-first proof outright (thousands of lines and its tests).
   Test-first becomes a review question: one reader checks that each
   behaviour change has a test that fails without it. Running every test on
   the tip and the weakening check stay.").

6. Sessions gate whenever a branch is ready; nobody waits for a turn
   (russ, 2026-12-12: "Yes dropping the exclusive landing turn is
   acceptable."). Before starting the gate, a session sends the others
   "landing" with its range, so they know main is about to move; when it
   has fast-forwarded it sends one line with main's new tip. If main
   moved first, rebase and run the gate again: what the other landing
   did not touch comes from the cache. A session whose pass was voided
   this way may send "next: TIP"; the others still gate, and may stack
   on that tip, but fast-forward only after its tip line.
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
3. Effort goes to dcfs, its tests and its model, not to more tooling
   ([repository tools](docs/rules/process/repository-tools.md)).
   `tools/agents` changes like any other code (russ, 2026-12-23: "I think
   we can unfreeze tools/agents now").
4. russ and a few sessions, with workers for bounded jobs. A worker gets a
   brief, does the job in a lane and reports; it does not coordinate.
