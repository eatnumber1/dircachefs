# Chain-routing evidence

The branch's base is main
`00f6f65fc26dab7e86ea38c10b32c0c07eeaaee5`.

- `red.log`: the tests commit `0f59a8f51803772741ecaa986c0c8437d186d408`
  ("F1029: tools/agents: tests: require the exact chain route"), with
  base production code unchanged. Eight of ten targets fail, including
  dashboard and coordinator regressions; the two unchanged targets pass.
- [carbon-red.log](carbon-red.log): tests commit `a4c02bc9e`, with its
  parent's production code. Admission, foreman and deferred-launch tests
  execute and fail. This supplies committed failing-first evidence for
  `a4c02bc9e`, `9f5e7d55f` and `f788741dc`, whose bodies cite ignored
  `.review/carbon-*.log` files. Those existing bodies are unchanged.
- [green.log](green.log): code and tests at `0bbf52221`.
  All ten targets execute and pass;
  `--nocache_test_results` makes this capture independent of prior caching.
- [weakens.log](weakens.log): `//tools:weakens_tool` over
  `0f59a8f51803..HEAD` (first commit included); it
  lists the deleted sweep test cases and changed expected values and
  accepts the tests commit's `Weakens:` trailer. The measured tip is
  `0bbf52221`, as its `slice:` line records.
- [test_first.log](test_first.log): the history check from `0f59a8f51803`
  through `0bbf52221`, identified by its `slice:` line.
  It accepts the slice: all eight changed agent test targets fail at first
  and all fourteen selected targets pass at last.

The earlier green and history captures measured `8255e8c2e1e0`, not later
production and test changes in `a4c02bc9e`, `9f5e7d55f` and `f788741dc`.
The replacement captures above measure `0bbf52221`, including those changes
and the required-entry, refusal-advice and empty-flag refactors. The new
documentation commit adds only captures and note text on top of that tip.

The test commands include `screen_driver_test`, allow 2700 seconds for
`foreman_test`, use no fast config, and
retain `--test_summary=short` per-target lines, so cached results are
explicit. Each capture's header is the `command:`, `cwd:`, `exit:` and
`date:` form `docs/rules/process/evidence-from-captures.md` requires,
written by the one command that ran the tool and printed the body after
`---`.
