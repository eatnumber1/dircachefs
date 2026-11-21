# F1152: spend the promotional API credit deliberately

Row F1152 (`docs/plan/followups/F1152.tsv`); russ, 2026-11-20: "Spend
promotional deliberately". The credit was granted 2026-11-07 ($200) and
expires 2026-12-10; on 2026-11-20 it stood at 70.2%. Main's brief set three
parts, in order, each test first. The captures are in
`docs/plan/notes/f1152-promo-credit/captures/`.

## Part 1: the purchased balance is never spent

**Found.** Nothing can spend the purchased balance, and no bug. The forwarder
and the route admit against `api_credit.remaining_micro`, the Console's
latest promotional reading less the ledger since it
(`api_proxy.Proxy.admit_locked`, `api_route.ApiRoute.refusal`, both through
`api_credit.admissible` with `api_credit.MARGIN_MICRO` kept back), and
`console_balance.parse_balance` reads that reading from `promo_tranches`
alone: `amount_without_scoped_credits` is kept as `purchased` and printed,
never recorded.

Tests that already pinned it, all on readings written straight to the
ledger:

- `api_route_test.RefusalTest.test_the_purchased_balance_is_not_reachable`
  and `test_a_newer_console_reading_below_the_margin_refuses_the_start`: a
  promotional reading at or below the margin refuses the run;
- `api_route_test.RefusalTest.test_the_proxy_refuses_what_the_promotion_less_the_margin_cannot_pay`:
  the forwarder answers 403 "exhausted";
- `console_balance_test.ParseBalanceTest.test_the_promotional_tranche_is_the_pool`
  and `test_a_reply_of_another_shape_is_refused` (an empty
  `promo_tranches`).

None went from the Console's reply to the refusal, so
`api_route_test.PurchasedBalanceTest` does, through
`console_balance.main` (`read --record`), `ApiRoute.refusal` and a request
to the forwarder:

- `test_a_large_purchased_balance_beside_a_small_promotion_refuses`: a
  $100,000 purchased balance beside $1.00 of promotion refuses the run, and
  the forwarder answers 403;
- `test_the_forwarder_admits_up_to_the_promotion_alone`: with $50.00 of
  promotion, what is left after a call is the promotion less the call;
- `test_a_reply_with_no_promotional_tranche_refuses`;
- `test_an_expired_tranche_is_not_counted`: a tranche that expired with
  $150.00 on it, alone or beside a live one, is never admitted against:
  the route, `remaining_micro` and the forwarder (503) refuse because the
  window recorded does not hold the time, and none names the $150.00.

They pass on main's code, so commit e60154e58 is tests only:

```capture=docs/plan/notes/f1152-promo-credit/captures/part1-tests.txt
//tools/agents:api_route_test                                            PASSED in 4.5s

Executed 1 out of 1 test: 1 test passes.
```

One loss, not a safety bug, and not fixed here: `parse_balance` takes the
tranches that expire first, expired or not. If the Console listed an expired
tranche beside a live one, the window recorded is the expired one's, and
every reader refuses ("does not hold") until the Console stops listing it;
the live tranche is unspendable meanwhile. Whether the Console lists expired
tranches is not known. The "beside a live one" case of
`test_an_expired_tranche_is_not_counted` pins that loss, the live $1.00
refused, until F1165 lands (the row to make `parse_balance` drop an expired
tranche and take the earliest expiry among the live ones); its assertions
stay as they are until then.

## Part 2: `api/MODEL#EFFORT`

**Answer for Main: on main's code `api/claude-opus-5-5#medium` does not
work; after this branch it does, as `max/MODEL#EFFORT` does.**

**Found.** It failed three ways:

- `api_route.model_of` returned `claude-opus-5-5#medium`, which has no price,
  so `ApiRoute.refusal` refused the run before it started:

```capture=docs/plan/notes/f1152-promo-credit/captures/part2-red-foreman_test.txt
AssertionError: 'high' not found in 'foreman: api/claude-opus-5-5#medium has no price in api_prices.py, so the forwarder would refuse it; not starting.\n'
```

- `model_chain.parse_entry` took any `api/` entry for an OpenCode one, so
  `model_chain.py foreman-args` printed `--backend opencode`, which would
  run `opencode` on a provider named `api`:

```capture=docs/plan/notes/f1152-promo-credit/captures/part2-red-model_chain_test.txt
AssertionError: Tuples differ: (0, '--backend opencode\n--model api/claude-opus-5-5#medium\n', '') != (0, '--backend api\n--model api/claude-opus-5-5\n--effort medium\n', '')
```

- `foreman.same_reviewer` did not know the entry, so `--deciding-review`
  refused it.

`admission.py check` already judged `api/claude-opus-5-5#medium` by the
credit pool (`admission_test.ApiCreditTest.test_an_api_entry_with_an_effort_is_judged_by_the_credit_pool`
passed on main; commit b191dd90e pins it; its run on main is
`captures/part2-pin-on-main-admission_test.txt`).

**Did** (commit dbffabb2e, tests 0a5e70021). As `max/` does it:
`model_chain.parse_entry` makes `api/M#E` the Entry `("api", "api/M", E)`,
its effort checked against `model_chain.CLAUDE_EFFORTS`, so `foreman-args`
prints `--backend api`, `--model api/M`, `--effort E`; `foreman.py` takes
`--backend api`. `api_route.model_of` drops the `#EFFORT` and
`api_route.effort_of` gives it; `foreman.run_foreman` passes it to the CLI as
`--effort` and refuses a `--effort` that names another.
`foreman.same_reviewer` matches the new backend, and
`cost_data.BACKEND_AGENTS` maps it (an api/ entry draws no weekly pool).

Tests: `api_route_test.ModelOfTest.test_an_effort_suffix_is_the_effort_not_part_of_the_model`;
`model_chain_test.ModelChainTest.test_foreman_args_for_api_carries_the_effort`
and `test_api_entry_with_an_unknown_effort_is_refused_with_the_line`;
`foreman_test.ClaudeBackendTest.test_an_api_entry_gives_the_cli_its_effort_and_model`
(the CLI gets `--effort medium` and `--model claude-opus-5-5`, the
forwarder answers 200) and
`test_an_api_entrys_effort_and_a_different_effort_flag_refuse`;
`foreman_test.DecidingGuardTest.test_an_api_entry_with_an_effort_decides_by_its_model`;
and, a guard green before and after (commit 0fa130050),
`cost_model_test.EdgesTest.test_an_api_entry_draws_no_weekly_pool`.
Green:

```capture=docs/plan/notes/f1152-promo-credit/captures/part2-green-foreman_test.txt
//tools/agents:foreman_test                                              PASSED in 311.8s

Executed 1 out of 1 test: 1 test passes.
```

`foreman-args ENTRY --review ROLE` whose pick is an `api/` reviewer
printed `--review-backend api`, which foreman's `--review-backend` refuses
(an API run's reviews do not run on the API, `foreman.run_foreman`); on
main it printed `--review-backend opencode`, as wrong. Commit f0e6cf7e2
made it refuse the pick by name, exit 2; its test
(`test_foreman_args_review_refuses_an_api_reviewer`) was red on the code
before it, at ec843b143, the tests' commit:

```capture=docs/plan/notes/f1152-promo-credit/captures/part2-red-review-model_chain_test.txt
AssertionError: Tuples differ: (0, '--backend opencode\n--model pa/mid\n-[54 chars]5\n') != (2, '')
```

That refusal would stop a dispatch the chain drives, a role whose reviewer
pick is an `api/` entry; no such dispatch was run.

The pick now passes over every `api/` entry of the reviewer chain before
it reads availability and cost (`model_chain.review_skip`, given to
`cmd_pick`), writes one stderr line naming the entries passed over, takes
the next entry, and exits 3 when none is left (commit 7abb5b590, tests
3a699957c). F1163 is to add an api review backend (the row to run
foreman's review rounds on the API credit, `--review-backend api`), which
would end the skip. `model_chain_test.ModelChainTest.test_foreman_args_review_skips_an_api_reviewer`
(the chain `api/claude-opus-5-5#medium`, `pa/big#high` prints
`--review-backend opencode` and `--review-model pa/big#high`) and
`test_foreman_args_review_of_api_entries_only_is_exhausted` replace the
refusal's test; red on the code before.
`test_foreman_args_review_skips_an_api_reviewer`:

```capture=docs/plan/notes/f1152-promo-credit/captures/part4-red.txt
AssertionError: Tuples differ: (2, '') != (0, '--backend opencode\n--model pa/mid\n-[51 chars]h\n')
```

`test_foreman_args_review_of_api_entries_only_is_exhausted`:

```capture=docs/plan/notes/f1152-promo-credit/captures/part4-red.txt
AssertionError: Tuples differ: (2, '') != (3, '')
```

A `non_deciding` `api/` entry of the reviewer chain is passed over too and
gets no "non-deciding" line (`model_chain.pass_over`, commit 55f7ae406).
Its test, `test_review_pick_passes_over_a_non_deciding_api_entry` (commit
f3fd049bd), was red on the code before, in a run of its own:

```capture=docs/plan/notes/f1152-promo-credit/captures/part4-red-non-deciding.txt
AssertionError: Tuples differ: (0, 'pa/big#high\nnon-deciding api/claude-haiku-5-5\n') != (0, 'pa/big#high\n')
```

`captures/part4-red.txt` is one run of the part-4 tests with the four
fixes reverted; each tests-only commit's body quotes its own failure.

Three more fixes of the API route, each test first, red in the same run:

- `foreman.py --backend api` with a `--model` that is not
  `api/MODEL[#EFFORT]` is a usage error (commit e0e58e81f, tests
  b89ae959f); `--deciding-review --model claude-opus-5-5` crashed in
  `same_reviewer`:

```capture=docs/plan/notes/f1152-promo-credit/captures/part4-red.txt
TypeError: can only concatenate str (not "NoneType") to str
```

- `api_route.model_of('api/#medium')` is None, not `''` (commit
  e0899ba8c, tests b68e49b81):

```capture=docs/plan/notes/f1152-promo-credit/captures/part4-red.txt
AssertionError: '' is not None
```

- `quota_share.pool_of` counted an api run's ledger row (agent
  `claude-cli`, the bare model, `requested=api/MODEL` in its notes) in the
  Claude plan week; it now gives it no weekly pool (commit bb08c292e, tests
  4827caf88):

```capture=docs/plan/notes/f1152-promo-credit/captures/part4-red.txt
AssertionError: 'Claude week' is not None
```

## Part 3: the credit paced from its last reading

**Found.** `admission.pace_refusal` drew every line from the window's start,
the target by the share of the period gone (`admission.pace_line`; a
`monthly` pool's period is 30 days). For the credit it did one of two
things, by how the local pool names the route:

- a pool whose `providers` list `api` (the seed's form) was exempt, taken
  for a bought credit, so only its target bound it: not paced at all;
- a pool reached by `routes = ["api/"]` was paced from the window's start,
  34.6% at 2026-11-20T11:50:48Z, so every job waited until about
  2026-12-01, the hold Erlang reported:

```capture=docs/plan/notes/f1152-promo-credit/captures/part3-red-admission_test.txt
FAIL: test_a_job_of_a_few_dollars_is_admitted (__main__.CreditPaceTest.test_a_job_of_a_few_dollars_is_admitted) (form={'routes': ['api/']})
```

```capture=docs/plan/notes/f1152-promo-credit/captures/part3-red-admission_test.txt
AssertionError: False is not true : Anthropic API credit at 70.2% plus 0.00 reserved and 2.00 job points would be ahead of its pace line of 34.6% (the target by the share of its period gone, at least the job's points; pace_week_pools is on): refused
```

`~/.config/dcfs/pools.toml` was not readable to the run (it is outside the
lane and the trees a writing worker may read), so which form the local pool
has is not confirmed. The new tests cover both.

**The model first** (commit eabc935a2). Pacing is modelled in
`formal/admission_combined.tla`, for one generic pool. The credit's line is
new, so `formal/admission_grant_pace.tla` models it
([README](../../../formal/README-admission-grant-pace.md)). Its design holds
`GrantPaced`, `NotHeldByWindowLine` and `GrantTurnAdmitted`, and main's two
lines are known bugs:

```capture=docs/plan/notes/f1152-promo-credit/captures/part3-model.txt
//formal:admission_grant_pace_test                                       PASSED in 11.9s
//formal:known_bug_admission_grant_pace_unpaced_test                     PASSED in 2.3s
//formal:known_bug_admission_grant_pace_window_test                      PASSED in 2.8s
```

**Did** (commit d0831bfdc, tests a6a48a7a1). `admission.credit_pace_refusal`
paces a pool that `admission.funds_api` (by `providers` or `routes`) on
`admission.credit_line`: from `admission.credit_anchor`, the first reading
at the meter's current level, to the pool's target at its expiry, by the
share of that time gone. `pace_refusal` now leaves every such pool to it.
The window (the reading's `resets`), the target and the reading come from
the pool and the meter; no constant is added. The change is kept to the
credit: `funds_api` is the test, and no other pool's line moves
(`CreditPaceTest.test_no_other_pools_line_moves`: an Ollama month with the
same readings keeps its line of 34.6%).

`credit_line` keeps no `max(..., 0.0)` clamp on the share of time gone
(commit c9db1ae80): `credit_pace_refusal`, its one caller, keeps only the
readings at or before `now`, so the anchor is never after `now`. The pin
of that filter is
`CreditPaceTest.test_a_reading_after_now_is_ignored` (commit f84b32211):
a reading of 75.0% an hour after `now` leaves the line at 77.6%. It passes
on the code; with the filter removed in the work tree it fails, the line
falling below the later reading:

```capture=docs/plan/notes/f1152-promo-credit/captures/pin-reading-after-now-red.txt
AssertionError: False is not true : Anthropic API credit at 75.0% plus 0.00 reserved and 2.00 job points would be ahead of its pace line of 74.9% (from its reading of 75.0% at 2026-11-20T12:50:48Z to its target of 99% by its expiry 2026-12-10T00:00:00Z): refused
```

With this pool's numbers (70.2% since 2026-11-13T17:25:40Z, target 99,
read 2026-11-20T11:50:48Z) the line is 77.6%: a $4.00 job (2 points) is
admitted, a $40.00 job (20 points, under the target) is refused. A day
after the meter moves the line has earned a day's share, 1.40 points: $2.00
fits and $4.00 waits.

How it behaves, for Main:

- the share since the anchor accrues while nothing is spent. A week idle
  earned 7.4 points ($14.80), so one job up to that is admitted at once,
  and after it the line starts again from the new reading. The anchor is
  never older than the history admission reads (`pools_history.json`
  started at 2026-11-13T12:37:49Z on 2026-11-20), which bounds the accrual;
- by `pace_exempt`, a deciding review of class 1 (or of no class) is not
  paced, and neither is a pool no chain entry draws. The week pools'
  stopgap (`week_pace_exempt`, F1100) exempts a deciding review of any
  class there, but not on the credit. The chains have no
  `api/` entry yet, so until Main adds one only the target binds the credit;
  the entry turns the pacing on;
- `pace_week_pools` (F971, F985) does not switch it off;
- the seed's pool (`tools/agents/config/pools.toml`) still has target 95;
  the local file's 99 is Main's.

Tests: `admission_test.CreditPaceTest` (both pool forms, through
`admission.admit` and through `admission.main` `check`) and
`admission_test.PaceTest.test_the_credit_is_not_paced_by_the_window_line`,
named `test_a_purchased_credit_is_not_paced` before F1152, whose premise, a
bought credit, was wrong; its assertion is unchanged, and the rename's
commit carries a `Weakens:` trailer, since `weakens_tool` counts a renamed
case as a deleted one. Red, 11 failures on main's code; green after:

```capture=docs/plan/notes/f1152-promo-credit/captures/part3-red-admission_test.txt
Ran 196 tests in 3.218s

FAILED (failures=11)
```

```capture=docs/plan/notes/f1152-promo-credit/captures/part3-green-admission_test.txt
//tools/agents:admission_test                                            PASSED in 4.1s
```

## The test-first check

`bazel run //tools:test_first_tool` judges the branch as one slice, from
its first commit: that commit changes only tests, and each test whose source
it changes must fail there. Part 1's tests pass on main's code, which is its
finding, so the branch starts with part 2's red tests (0a5e70021), and the
green pins (e60154e58, b191dd90e, 0fa130050) come after part 2's fix.

Commit ec843b143 holds two tests under one subject, one red and one a pin.
`model_chain_test.ModelChainTest.test_foreman_args_review_refuses_an_api_reviewer`
was red, and `api_route_test.PurchasedBalanceTest.test_an_expired_tranche_is_not_counted`,
whose assertions it tightened, passed on the code before it. The same run:

```capture=docs/plan/notes/f1152-promo-credit/captures/part2-red-review-model_chain_test.txt
FAIL: test_foreman_args_review_refuses_an_api_reviewer (__main__.ModelChainTest.test_foreman_args_review_refuses_an_api_reviewer)
```

```capture=docs/plan/notes/f1152-promo-credit/captures/part2-red-review-model_chain_test.txt
//tools/agents:api_route_test                                            PASSED in 1.4s
```

## The captures the commit bodies cite

The commit bodies quote these captures. A capture's header is the run's
own, so its `code:` field names the hash the commit had when the run was
made. Rewording commit messages changed those hashes but kept every tree.
Every run before the rebase was made on base abaf8c649; the branch was
then rebased onto main 01bbff3cd, which changed every hash and tree.
Hashes in this note name the rebased commits; the trees named here are
the commits' trees on base abaf8c649. The header of such a run, where it
names a branch commit, says in parentheses the hash the commit had
before the rebase. `rebase-checks.txt`, `rebase-test-first.txt` and
`rebase-subjects.txt` were run at 2b9c00a90, the branch rebased onto
01bbff3cd.

| Capture | `code:` names | Branch commit, tree on abaf8c649 |
|---|---|---|
| `at-cost-model-api-entry.txt` | 0030c6cf6 | 0fa130050, 32c652411 |
| `at-credit-pace-tests-red.txt` | 19a8fe13e | a6a48a7a1, 6a33b1bf6 |
| `at-api-route-purchased.txt` | 2cfe09fc3 | e60154e58, 3785c5cc5 |
| `at-repo-shape-long-lines.txt` | 54b5c5ae2 | 9b0ed89d4, ec6e6db12 |
| `at-grant-pace-model.txt` | 5797be072 | eabc935a2, 65c97187f |
| `at-grant-pace-known-bugs.txt` | 5797be072 | eabc935a2, 65c97187f |
| `at-pass-over-non-deciding.txt` | 7cdf6173f | 55f7ae406, 881f56848 |
| `at-admission-api-effort.txt` | bbb53e062 | b191dd90e, e3a5a79fb |
| `at-repo-shape-note.txt` | bbd98ee9a | 85d200e39, c26c8a829 |
| `at-repo-shape-f1163-row.txt` | ccb6d2e7f | 9ecb360ef, 23a25f329 |
| `at-repo-shape-row-done.txt` | f34da0dfd | 0bf952459, 6e168e3c2 |
| `admission-clamp-dropped.txt` | 1cee652ba | c9db1ae80, a47574e9b |
| `checks-requested-pattern.txt` | 85d102469 | 4c74e4dab, 1a44d9251 |
| `checks-split-span-red.txt` | 8d5ee2a95 | 912196fd8, aabfbf557 |
| `checks-split-span-joined.txt` | bbede5533 | 14db2a642, bfd3cb16e |

Four runs were of a work tree with edits not yet committed; the edits were
committed right after each run, as the commits named here:

- `model-chain-api-route.txt`: f3fd049bd's tree, with the edits committed
  as 55f7ae406 and c736b72b7;
- `checks-route-fixes-wt.txt`: c736b72b7's tree, with the edits committed
  as 856a7a068, ee382785e, 07ca94bc8, c97ea511c and 3f752f68c;
- `checks-pick-docstring-wt.txt`: its `code:` 1ffff41a3 is 3f752f68c
  (tree bc546c89b), with the edits committed as 94a1492a2 and 8d2ac9c96;
- `checks-exit-3-readme-wt.txt`: its `code:` 9e008310f is 9733ca4a6
  (tree 83726dddc), with the edits committed as 373c2c80e, 1f57f4a66,
  212a51894, c9db1ae80 and fd6f405c7. `at-api-route-constant.txt` is the
  same ten targets run at fd6f405c7.

`at-repo-shape-new-hashes.txt` and `at-repo-shape-new-hashes-2.txt` are
runs of `//tools:repo_shape_test` at 9733ca4a6 and 31086cdfd.

## Not done

The row's item (3), a proposal of which roles' chains gain an `api/` entry,
was not in Main's brief for this worker; chain edits are Main's.
