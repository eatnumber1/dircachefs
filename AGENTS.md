# Working on dcfs

This page is the whole process (russ, 2026-12-10). The files under
`docs/rules/` are what it replaced: read them for what russ wants from the
code, not as rules.

## What protects the product

1. A change of behaviour starts with a test that fails, then the fix.
2. Tests pass before a change reaches main. Run the tests the change
   affects, through Bazel, in QEMU guests where they need root or the
   kernel.
3. The coverage baseline never drops. Warnings and clang-tidy's findings
   are errors.
4. No test is weakened to make it pass or run faster.

## What protects the machine

1. Docker here is production: touch only containers we started.
2. Never print, log or send a credential.
3. Never push or publish unless russ asks.
4. Stop a process only by its exact, checked PID.
5. On a permission denial, stop and say so.

## How a change lands

1. Work in a lane, on a branch, in small pieces.
2. A change to code gets one review: one reader reads the diff once and
   reports defects in behaviour or in tests, nothing else. A fix is read
   by itself. Commit messages, rows and wording are not reviewed.
3. Docs, the plan and follow-up rows need no review.
4. Amend and squash freely. A change is one commit on main, with a subject
   that says what it does and a Co-Authored-By trailer.
5. To land: rebase on main, run the affected tests, fast-forward main.
   Each session russ talks to lands its own branches, only by a
   fast-forward (`git merge --ff-only`) from a clean main checkout,
   then sends the other sessions one line with main's new tip. A
   fast-forward that is refused means main moved: rebase and test
   again. Nobody works in the main checkout; a worker never touches
   main.

## How we stay fast

1. A rule is a check that fails the build. Anything else is advice and
   belongs on this page or nowhere.
2. Before adding process, delete some.
3. `tools/agents` is frozen. Effort goes to dcfs, its tests and its model.
4. russ and a few sessions, with workers for bounded jobs. A worker gets a
   brief, does the job in a lane and reports; it does not coordinate.
