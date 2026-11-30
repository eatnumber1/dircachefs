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
`--deferred-launches`. `model_chain.py` passes none of them; it loses only
a comment that named one.

Left as it is: `deferred_launch.py`'s `bucket_state` reads each
reservation's `charges`. It passes no flag: the deferred-launch sweep
compares that state between retries. Since part 1 a reservation's charges
are empty (`admission_reservations.py`'s docstring), so that branch reads
nothing; whether it goes is the Concierge's call, outside this scope.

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

They pass on the rebased branch, where every small and medium test of
`//tools/...` passes (`captures/green_tip.log`, run with
`--test_size_filters=small,medium` so that `foreman_test` runs too, at
the commit before the one that adds the capture, as its header records):

```capture=docs/plan/notes/f1276-ignored-flags/captures/green_tip.log
Executed 187 out of 187 tests: 187 tests pass.
```

The code commit deletes six tests that asserted the flags were passed
(three in `foreman_test`, three in `foreman_session_test`) and
`admission_test`'s `--dispatching-turn` subcase of `test_no_job_is_exempt`;
its `Weakens:` trailer names them.
