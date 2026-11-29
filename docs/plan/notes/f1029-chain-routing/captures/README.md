# Chain-routing evidence

Historical captures below use pre-rebase hashes; the parent note's
"Rebase onto current main" table maps only the 23 original commits.
The restart red runs and the replacement green run use post-rebase
commits, not entries in that table.

- [restart-pick-red.log](restart-pick-red.log): production at
  `d02553a1a`, with `tools/agents/foreman_test.py` from corrected
  tests-only tip `c773a051e` (the regression starts in `d5f9bd576`).
  The role-only launch waits on the Go Haiku entry, then its reservation
  restart runs the changed free-model pick. The new model assertion fails.
  `15c038689` preserves the admitted route; `5eadc6f93` keeps routing
  environment separate from the five launcher identity variables.
- [waiting-api-route-red.log](waiting-api-route-red.log): production at
  `5eadc6f93`, with `tools/agents/foreman_test.py` from `99c4efd08`, where
  the test method is the one `green.log` passes; the file in `7e262d47c`
  has assertions on names that do not exist.
  Only the waiting-API restart test runs, uncached; it fails because the
  restart names `max/claude-opus-5-5` instead of `api/claude-opus-5-5`.
  The unchanged body of `7e262d47c` cites `restart-pick-red.log`, which
  measures the Go pick test, not this API regression.

The original base was main `00f6f65fc26dab7e86ea38c10b32c0c07eeaaee5`;
the rebased base is `a6c444e0fd1048e3fbcc780f9380c57141d8f24a`.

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
- [restart-argv-red.log](restart-argv-red.log): production at
  `26ab4610c^` (`8de1efad6`), with `tools/agents/foreman_test.py` from
  tests-only commit `71150b9f6`. Both new separator subcases fail, as
  does the existing starter/reservation case. This supplies the missing
  committed failing-first evidence for `26ab4610c`; its body is unchanged.
- [green.log](green.log): measured at `7ccda540f` (source and tests as in
  `b99d02f4b`, the last commit that changed source), including the
  restart regressions through `c773a051e` and the API route assertion
  and fix in `7e262d47c`, with its fixture correction in `99c4efd08`.
  The prefix refactors in `392277121` and `b99d02f4b` derive the
  restart-tail offset from the command prefix shared by production and
  the unchanged assertions.
  The capture-only commit after the run replaces only this capture. The README
  text the run measured is `7ccda540f`'s; docs commits after the run
  (`cc0a4891f`, `df04aa203` and later ones) reworded both READMEs and
  changed no source or tests.
  All ten routing targets, seven reservation/dashboard/priority/API targets,
  repository shape and commit subjects execute and pass together with
  `--nocache_test_results` (19 targets). This is the sole
  retained passing test capture and covers the integration fixes in
  `26ab4610c` and `3af646809`, whose old bodies cite ignored logs,
  as does `eff79e052`. Those bodies are unchanged.
- [empty-flag-red.log](empty-flag-red.log): production at `69af5bd92`,
  with `tools/agents/model_chain_test.py` from `0bbf52221`. The target
  executes and fails because `flag_present_empty` does not yet exist.
  This supplies the missing red evidence for `0bbf52221` without changing
  its body or claiming the history check covered that later commit.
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
fixes. Superseded passing captures `advice-test-first.log`,
`final-targets.log` and `fast-suite.log` were removed, not kept beside it.
The historical history capture ends at pre-rebase `0bbf52221`,
but only checks targets changed in its selected first commit. The
empty-flag change's red evidence is the separate `empty-flag-red.log`, not
`test_first.log`.

The routing test command includes `screen_driver_test`, allows 2700
seconds for `foreman_test`, uses no fast config, and the test commands
retain `--test_summary=short` per-target lines, so cached results are
explicit. Each capture's header is the `command:`, `cwd:`, `exit:` and
`date:` form `docs/rules/process/evidence-from-captures.md` requires,
written by the one command that ran the tool and printed the body after
`---`.
