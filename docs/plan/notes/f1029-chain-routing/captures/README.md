# Chain-routing evidence

Historical hashes below, except the retaken green run, are pre-rebase
hashes; the parent note's
"Rebase onto current main" table maps them to the rebased branch.

The branch's base is main
`00f6f65fc26dab7e86ea38c10b32c0c07eeaaee5`.

- `red.log`: the tests commit `0f59a8f51803772741ecaa986c0c8437d186d408`
  ("F1029: tools/agents: tests: require the exact chain route"), with
  base production code unchanged. Eight of ten targets fail, including
  dashboard and coordinator regressions; the two unchanged targets pass.
- [normalized-demand-red.log](normalized-demand-red.log): normalized-demand
  tests commit `a4c02bc9e`, with its
  parent's production code. Admission, foreman and deferred-launch tests
  execute and fail. This supplies committed failing-first evidence for
  `a4c02bc9e`, `9f5e7d55f` and `f788741dc`, whose bodies cite ignored
  `.review/carbon-*.log` files. Those existing bodies are unchanged.
- [green.log](green.log): rebased code and tests at `3af646809`, with
  the note and capture documentation updates not yet committed.
  This replaces the pre-rebase green run; no other capture was retaken.
  All ten targets execute and pass;
  `--nocache_test_results` makes this capture independent of prior caching.
- [empty-flag-red.log](empty-flag-red.log): production at `69af5bd92`,
  with `tools/agents/model_chain_test.py` from `0bbf52221`. The target
  executes and fails because `flag_present_empty` does not yet exist.
  This supplies the missing red evidence for `0bbf52221` without changing
  its body or claiming the history check covered that later commit.
- [advice-test-first.log](advice-test-first.log): the full capitalized
  advice assertion later committed in `d84cb2344`, run on production the
  worker reports as unchanged from `dcdf2d520`; the capture itself names no
  commit or tree. The foreman target executes and passes before refactoring.
- [final-targets.log](final-targets.log): the working tree subsequently
  committed as `0f7e902d1`. All ten agent targets plus `repo_shape_test` and
  `commit_subjects_test` pass; per-target lines distinguish executed and
  cached results. Foreman has a 2700-second timeout.
- [fast-suite.log](fast-suite.log): committed code and docs at `0f7e902d1`.
  `bazel test --config=fast //tools/...` passes all 185 tests, with executed
  and cached results distinguished. This replaces the unsupported full-suite
  claim in the unchanged `50a052cd1` body with an identified measured tip.
- [weakens.log](weakens.log): `//tools:weakens_tool` over
  `0f59a8f51803..HEAD` (first commit included); it
  lists the deleted sweep test cases and changed expected values and
  accepts the tests commit's `Weakens:` trailer. The measured tip is
  `0bbf52221`, as its `slice:` line records.
- [test_first.log](test_first.log): the history check from `0f59a8f51803`
  through `0bbf52221`, identified by its `slice:` line.
  It accepts the slice: all eight changed agent test targets fail at first
  and all fourteen selected targets pass at last.

The retaken green capture includes all rebased patches and integration
fixes. The historical history capture ends at pre-rebase `0bbf52221`,
but only checks targets changed in its selected first commit. The
empty-flag change's red evidence is the separate `empty-flag-red.log`, not
`test_first.log`.

The ten-target test command includes `screen_driver_test`, allows 2700
seconds for `foreman_test`, uses no fast config, and the test commands
retain `--test_summary=short` per-target lines, so cached results are
explicit. Each capture's header is the `command:`, `cwd:`, `exit:` and
`date:` form `docs/rules/process/evidence-from-captures.md` requires,
written by the one command that ran the tool and printed the body after
`---`.
