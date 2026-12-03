# F1163: foreman's reviews run on the API route

A foreman run's review rounds could not spend the Anthropic API credit:
`--review-backend` took agy, claude or opencode, and
`model_chain.py foreman-args --review` passed over every `api/` reviewer
entry
(`review_skip`). So the credit's entries in the reviewer chains, such as
`api/claude-opus-5-5` in `[dcfs-reviewer]` of the maintainer's local chain
file (`~/.config/dcfs/model_chains.toml`, outside the repository), were
never picked. The Concierge asked for the row's work on 2026-12-01,
with russ's words of that day: "Treat this like any other quota pool
(agy, nvidia, ollama, etc), and make it fully integrated into our
tooling." The Concierge's two requirements (not russ's words): the
forwarder's cap applies to a review as to a worker, and `review_skip`
goes away with its test. Main put the row next after F1276's cleanup
(2026-12-01, not russ's words).

## The change

`foreman.py`'s `--review-backend` takes `api`, and `--review-model` must
then be `api/MODEL[#EFFORT]`; any other review model is refused, exit 2. Each
review is the one-shot `claude -p` review (`run_claude_review`) on the
credit, through a forwarder of its own, as an `api/` worker's session
is:

- its own `ApiRoute`, with its own run name and its forwarder's log and
  token file in `review{r}-api/` under the run's output, so a worker on
  the API and each review never share a token file;
- the forwarder's variables in the CLI's environment, the host's
  Anthropic credentials dropped, the key by the route's `apiKeyHelper`
  (`--settings`), and the entry's `#EFFORT` as `--effort`;
- the route's refusal before the run (a refusal, exit 2, before anything
  starts) and again before each review (the review fails with the
  reason and calls no API). That refusal is `api_route.refusal`, the
  worker's, so the forwarder's cap, the promotional credit only, holds
  for a review too;
- the review's cost is what the ledger says its route spent, and the
  ledger rows of any session that used the ledger name it as their cost
  source. The ledger is audited once at the end when a worker or a
  review used it;
- the run counts once as unaudited, however many of its sessions are on
  the credit: at the worker's route when the worker is on it, else at
  the first review's (`ApiRoute.start(count=...)`). `api_audit` refuses
  the route after `MAX_UNAUDITED` (3) runs with no Console reading, so a
  count per route would shut it after one run of a worker and two
  reviews.

The worker's route and each review's are made by one function,
`foreman.run_api_route`, and the CLI's environment on the route by one
method, `ApiRoute.cli_environ`. The lane sandbox passes the forwarder's
variables in when the reviews use the API, as it does for an `api/`
worker.

`model_chain.py` drops `review_skip`, `pass_over` and `cmd_pick`'s
`skip`; `cmd_pick` is as it was before F1152 added them. A reviewer
chain's `api/` entry is picked like any other, and
`foreman-args --review` prints `--review-backend api` with the whole
entry, `#EFFORT` included, as `--review-model`.

The row named three `model_chain` tests to turn. Two are turned, both in
`tools/agents/model_chain_test.py`:
`test_foreman_args_review_picks_an_api_reviewer` and
`test_foreman_args_review_of_api_entries_only_picks_the_first`; the
third, `test_review_pick_passes_over_a_non_deciding_api_entry`,
tested `review_skip` itself and goes with it, under the code commit's
`Weakens:` trailer.

## Failing first

The tests ("agents: F1163: tests: a review runs on the API route") fail
on the code before them (`captures/red_tests.log`, both targets; run
without `--config=fast`, since `foreman_test` is a medium test): the
parser refuses `api`, no review runs on the route, and `foreman-args`
passes the `api/` reviewer over.

```capture=docs/plan/notes/f1163-api-review/captures/red_tests.log
Executed 2 out of 2 tests: 2 fail locally.
```

The tests commit also changes the fake claude's API request. Its reserve
was below the fake upstream's reply, which poisons the credit ledger; no
test saw it, since a worker makes one call and nothing asks the ledger
after it. A run with API reviews asks it again before the second
review, which then refused.

Every small and medium test of `//tools/...` passes
(`captures/green.log`, run with `--test_size_filters=small,medium` so
that `foreman_test` runs too, at "agents: F1163: README: one code span
per line", as its header records; the commits after it change only the
plan):

```capture=docs/plan/notes/f1163-api-review/captures/green.log
Executed 187 out of 187 tests: 187 tests pass.
```

The captures' headers name cb9f806cf and 6115ead2f: the tests commit
was reworded after them to carry a `Weakens:` trailer, which the
weakens check asked for, and the commits above it were re-parented with
their trees unchanged, so each header's tree is still its commit's.
The branch before the reword is kept in lane 180's repository
(`~/Sources/dircachefs/lanes/lane-180`) at
`refs/keep/f1163-api-review/pre-reword-d09718886`.

### A run counts once as unaudited

The review found that each review's route counted the run again. The
tests ("agents: F1163: tests: a run with API reviews counts once as
unaudited") fail on the code before the fix
(`captures/red_unaudited.log`, `foreman_test` alone): a run of an `api/`
worker and two API reviews counted 3, and a run whose reviews alone are
on the credit counted 2.

```capture=docs/plan/notes/f1163-api-review/captures/red_unaudited.log
Executed 1 out of 1 test: 1 fails locally.
```

After the fix ("agents: F1163: a run with API reviews counts once as
unaudited"), every small and medium test of `//tools/...` passes
(`captures/green_tip.log`, at "plan: F1163: the note's opening wraps",
the commit before the capture's, as its header records):

```capture=docs/plan/notes/f1163-api-review/captures/green_tip.log
Executed 187 out of 187 tests: 187 tests pass.
```

A run before it at the same commit had one failure, `spool_git_test`,
a timeout at its 60-second limit with the host's load average near 29;
it passed alone in 46 seconds, and this change touches neither the test
nor what it tests.
