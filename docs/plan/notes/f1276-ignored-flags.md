# F1276: admission's callers stop passing the flags it ignores

After the quota rule's switch-over (row F1276, part 1, on main at
0712e2dde), `admission.py check` still accepted and ignored twelve flags
of the rules before it (`IGNORED_FLAGS`), and `foreman.py` and
`foreman_session.py` still passed some of them. The Concierge offered
the cleanup and Main lifted admission's stop for exactly that scope (both
2026-11-29, rows F1276 and F1243, not russ's words). Erlang delegated the
change by `--role dcfs-implementer` to yubaba/qwen3.8-27b#medium.

## The change

The callers stop passing the flags: `foreman.py`'s `_check_command` drops
`--chain-from`, `--cost-measurements` and `--dispatching-turn`, and
`foreman_session.py`'s `admission_refusal` drops
`--queued-from-sessions`, `--chain-from`, `--session-state`,
`--cost-measurements`, `--queued-at` and the queue age it computed for
the last. Both `COST_MEASUREMENTS` constants go, having no other reader.
Then `IGNORED_FLAGS` goes, so an unknown flag is argparse's
"unrecognized arguments" error again, exit 2. What `check` prints and its
other exit codes do not change.

No caller passes `--queued`, `--cost-bound-points` (only tests did),
`--work-expiry`, `--service-seconds`, `--efforts` or
`--deferred-launches`. `model_chain.py` passes none of them, but its
`default_admission_view` read `cost_measurements.json` (the
`--cost-measurements` file) only to hand it to `admission.pick_view`,
which does not read it; the read goes, and the view passes None. No
test can fail first on that: the read's every error was caught, so the
view's output does not change. Nothing in `tools/` reads or writes that
file any more.

Deferred: `deferred_launch.py`'s charges branch, in `bucket_state`, which
reads each reservation's `charges`. It is in this cleanup's scope (rows
F1276 and F1243). It passes no flag: the deferred-launch sweep compares
that state between retries. Since part 1 a reservation's charges are
empty (`admission_reservations.py`'s docstring), so the branch reads
nothing. The Concierge decided on 2026-11-30 that it goes in its own
slice after this branch lands, tests first, with a check that a launch
deferred under the old state's shape does not look changed only because
the key went away (the Concierge's, 2026-11-30, row F1276, not russ's
words).

With `--cost-bound-points` gone from the check argvs, `admission_test`'s
`bound` reached nothing (`JudgementCase.bound`, its two `bound -1` rows,
`join`'s parameter and its context key, which `admission.py` reads
nowhere), and it goes too. The judgement table those rows were in, with
its helpers, was called by no test at the base 853ac68c5, so none of it
ran; it goes as well, at Main's asking (2026-12-01, recorded in row
F1276 as Main's and not russ's words).

## Failing first

The tests ("agents: F1276: tests: admission check refuses an ignored
flag") fail on the code before them (`captures/red_368c500a4.log`, 3 of
3 targets fail; run without `--config=fast`, since `foreman_test` is a
medium test). They ran as 368c500a4, the commit's hash before the branch
was rebased onto 853ac68c5; that hash, which the capture's header and
the code commit's "Failing first" name, is kept in lane 29's repository
(`~/Sources/dircachefs/lanes/lane-29`) at
`refs/keep/f1276-ignored-flags/pre-rebase-5e33c33ee`. `land.py` rebases
again, so the branch's hashes are not main's: the commits are named here
by subject.

```capture=docs/plan/notes/f1276-ignored-flags/captures/red_368c500a4.log
Executed 3 out of 3 tests: 3 fail locally.
```

The tests commit's `admission_test` test was not the one that lands: it
read the parser's error from a stream it never passed, so it could not
pass even on the fixed code. The code commit, "agents: F1276: delete
admission's ignored flags and their feeders", fixed it to patch
`sys.stderr`, and its body does not say so. So the fixed tests were run
again on the code before the cleanup: a scratch commit, 2f9081b1a, not
to land, puts `admission.py`, `foreman.py` and `foreman_session.py` back
as they were at 853ac68c5 under the branch's tests as of "agents: F1276:
tests: drop the bound that fed --cost-bound-points". Later commits
changed the test files again: "agents: F1276: tests and README say what
they pin, not the history" rewrote the new tests' comments and the
backslash `with` (the capture's traceback still shows the old form),
"agents: F1276: tests: delete the judgement table no test called"
and "agents: F1276: tests: admission_test keeps shutil, which
others use" changed `admission_test.py`, and "agents: F1276: tests:
join's docstring prices nothing" changed only `join`'s docstring in it;
none of them changes what the three tests assert. The scratch commit is kept at
`refs/keep/f1276-ignored-flags/scratch-landed-tests-red` in lane 29's
repository. The three new tests fail there and nothing else does
(`captures/red_landed_tests.log`); the `admission_test` one fails at
the same `assertRaises`, with "SystemExit not raised":

```capture=docs/plan/notes/f1276-ignored-flags/captures/red_landed_tests.log
Executed 3 out of 3 tests: 3 fail locally.
```

They pass on the branch as rebased onto 853ac68c5, where every small
and medium test of `//tools/...` passes (`captures/green_tip.log`, run
with `--test_size_filters=small,medium` so that `foreman_test` runs too,
at c89f4f8a8, tree 9ffda26a2996, as its header records):

```capture=docs/plan/notes/f1276-ignored-flags/captures/green_tip.log
Executed 187 out of 187 tests: 187 tests pass.
```

c89f4f8a8 is "plan: F1276: the note and the row say what was run and
asked" as it was before "agents: F1276: tests: join's docstring prices
nothing" was reworded to carry its `Weakens:` trailer; it is kept at
`refs/keep/f1276-ignored-flags/pre-reword-659003d82` in lane 29's
repository, and the branch on 853ac68c5 with every commit since at
`refs/keep/f1276-ignored-flags/pre-land-rebase-3597a958a`. The branch
was then rebased onto main to land, first at 73662f929 (that tip kept
at `refs/keep/f1276-ignored-flags/pre-land-rebase-b85dd38f2`) and again
at 6f6914dcc, so the tree of each commit here also holds main's changes
since 853ac68c5; `land.py`'s gates run the tests at the tip that lands.

The code commit deletes six tests of the flags (three in
`foreman_test`, three in `foreman_session_test`): five asserted that a
flag was passed, and `foreman_test`'s
`test_a_job_no_turn_launched_names_none` asserted that a job no turn
launched passed no `--dispatching-turn`. It also deletes
`admission_test`'s `--dispatching-turn` subcase of
`test_no_job_is_exempt`. Its `Weakens:` trailer names them, with a
reason that says all six asserted the flags' presence; the corrected
reason is set beside it in "plan: F1276: two commit messages
corrected", and Main accepted it on 2026-12-01, as "plan: F1276: Main
judged the corrected flag cleanup reason" records.
