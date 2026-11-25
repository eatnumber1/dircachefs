# Chain-routing evidence

Both test captures were taken against main
`00f6f65fc26dab7e86ea38c10b32c0c07eeaaee5`.

- `red.log`: the tests commit `0f59a8f51803772741ecaa986c0c8437d186d408`
  ("F1029: tools/agents: tests: require the exact chain route"), with
  base production code unchanged. Eight of ten targets fail, including
  dashboard and coordinator regressions; the two unchanged targets pass.
- `green.log`: the final production and tests tree, code commit
  `138568172da71c60d6e5a6c8179fec8b1b3099da`
  ("F1029: tools/agents: route the launch through the chain's pick"),
  with the documentation commit applied. All ten targets execute and pass;
  `--nocache_test_results` makes this capture independent of prior caching.
- `weakens.log`: `//tools:weakens_tool` over
  `0f59a8f51803..HEAD` (first commit included); it
  lists the deleted sweep test cases and changed expected values and
  accepts the tests commit's `Weakens:` trailer.
- `test_first.log`: the history check from the final tests commit through
  the branch tip identified by its `slice:` line.
  It accepts the slice: all eight changed agent test targets fail at first
  and all fourteen selected targets pass at last. Production and test files
  are unchanged by the later evidence-only documentation amendment.

Each slice line identifies the measured tip before the evidence-only fold
that adds these captures and updates this index. That fold changes no
production or tests. The review-findings commits that follow the docs
commit have patches unchanged by the fold and change none of the measured code.

The test commands include `screen_driver_test`, allow 2700 seconds for
`foreman_test`, use no fast config, and
retain `--test_summary=short` per-target lines, so cached results are
explicit. Each capture's header is the `command:`, `cwd:`, `exit:` and
`date:` form `docs/rules/process/evidence-from-captures.md` requires,
written by the one command that ran the tool and printed the body after
`---`.
