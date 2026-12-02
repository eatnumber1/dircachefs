# Run-end sweep: repairs of the review

The reviewed history is unchanged; every repair is a commit on top.

## Repairs

1. **Writer-lock tests.** `deferred_launch_test.py:DeferredLaunchTest` probes
   a separate descriptor with `LOCK_EX | LOCK_NB` inside `_update_reason`
   and `_remove`, and in the sweep's start and the cancel's tell. Both real
   inner writers still run and their resulting state is checked. Lock
   ownership, not a timed wait, decides the result. Each probe's `open()`
   names `encoding="utf-8"`.
2. **The lock's order and its reason.** `main` runs `admit_waiting`, reads
   the ledger, then calls `sweep`, which takes `LOCK` over the idle telling
   and the record walk. The starter (`start_admitted`) works on admission's
   ledger and touches no record, and the ledger read must follow the
   starter's decision, which writes it. The foreman it waits for is the
   `--detach --reservation-id` parent (`_start_reserved`); it has no
   `--deferred-id`, so it never calls `remove` or `update_reason`, which run
   in the detached child that nothing waits for. Waiting while holding the
   lock would therefore not deadlock; the lock simply does not cover the
   starter. `deferred_launch.py` (module docstring and the `LOCK` comment)
   and `tools/agents/README.md` say this.
3. **The stub mechanism.** `mock.patch.object(foreman, "start_sweep")` is the
   one stub in both test modules; the helper, the source-regex meta-test and
   the hard-coded class list are gone.
4. **`start_sweep` releases both pipe ends on every exception.** It closes
   `write_end` unless Popen started the sweep, so a `ValueError` or an
   interrupt leaves nothing open; an `OSError` is still only reported.
   `foreman_test.py:test_a_sweep_start_that_raises_closes_both_pipe_ends`.
5. **A `--no-defer` run's end sweeps.** `--no-defer` only stops the run from
   deferring itself; its end frees capacity like any other, so
   `sweep_command` resolves the folder with `deferred_folder`, apart from
   that gate. The test is
   `foreman_test.py:test_a_no_defer_run_sweeps_an_existing_deferred_directory`.
6. **Which refusals sweep.** `main` sweeps at every end of `run_foreman` but
   a deferral or a stop (SIGTERM or SIGINT, whose handler,
   `stop_running_children`, raises `SystemExit`, which `main` does not
   catch), a refusal before the agent starts included (`run_foreman`
   returns a code, not whether the agent started), and `early_refusal` and
   `main`'s branch check, both before `run_foreman`, sweep only for a
   sweep's re-run (`--deferred-id`). The `--sweep-cmd` help,
   `tools/agents/README.md` and `sweep_at_run_end`'s docstring say so; the
   comment of `foreman_test.py:test_a_refused_run_starts_a_sweep_too` says
   which refusals sweep.
7. **The sweep's report is read without a timer.** `foreman_test.py:_reported`
   blocks on the fifo; Bazel's test timeout ends a sweep that never runs.
8. **The zombie check waits for the exit.**
   `test_an_exited_unreaped_run_releases_the_sweep` calls
   `os.waitid(P_PID, pid, WEXITED | WNOWAIT)` before it reads `/proc`, since
   the pipe closes in `exit_files` before `exit_notify` makes the zombie
   (kernel/exit.c, `do_exit`, linux v7.3-rc7).
9. **`sweep_at_run_end`'s docstring** names its callers: `main` at the end
   of `run_foreman` and at the branch check's refusal, and `early_refusal`;
   it says the returned raw fd must neither be closed nor
   kept: process exit, not object lifetime, releases the sweep.

## Evidence

All captures are under `docs/plan/notes/f1029-sweep-run-end/captures/`; each
header names its command, cwd, exit status, date and `head:` commit.

- `foreman-sweep-red.log`: the two tests of items 4 and 5 failing on the
  code before the fix, the failing capture of tests-only commit
  "F1029: tools/agents: red tests for the sweep's pipe and --no-defer".
- `lock-tests-mutation-red.log`: `deferred_launch_test` with the `flock`
  call of `_folder_lock` removed, which fails the six lock tests (the
  sweep's start, the cancel, `remove`, `update_reason`, two overlapping
  sweeps, the idle telling). It was a mutation of the working tree, reverted
  after the run; it is the failing capture of tests-only commit "F1029:
  tools/agents: probe locks without timing verdicts".
- `tools-presubmit-pass.log`: the one passing capture,
  `bazel test --config=presubmit //tools/...`, run on the committed tree
  its `head:` names, with `git status --short` empty. `--config=presubmit`
  runs the small and medium tests, so it includes `foreman_test` (medium),
  which `--config=fast` (small only) does not run, and `deferred_launch_test`
  and `model_chain_test`.

No failing capture exists for item 8: the race it removes is a matter of
scheduling, and `exit_files` before `exit_notify` is what the kernel source
shows, not a state the test can force.
