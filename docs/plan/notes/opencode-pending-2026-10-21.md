# Pending bookkeeping, OpenCode session of 2026-10-21

Items for the next clerk batch (plan, log, ledger), recorded here as they
arise so none is lost. Delete each line once the batch lands it.

- 26.46 investigation (Sonnet 5.5 high, session
  `ses_e9e5fe1e1ffeYxnkpVTO6hfmMt`): cause (b), a real race. A SIGKILLed
  daemon's descriptors close newest first through task_work, so the
  helper lock goes before the cache database lock; under host CPU
  pressure the next mount is refused. Failures 2 and 3 follow from 1.
  Tests-only commit `5d2f8924` (was `52634f18`) on lane-2 `step-26.46`;
  failing first 5 of 5 at 77% pressure, passing 5 of 5 idle. Fix
  dispatched to dcfs-protocol (session `ses_e9e2d30c1ffe0OUqxPY2vm1tHG`),
  mechanism: one lock, the helper waits on the cache database's own lock.
- russ, 2026-10-21: "CI should catch this bug, but the 'no timers' and
  'load independent' rules still hold"; he agreed to the orchestrator's
  ideas 1, 2 and 3. Ideas 2 (a deterministic test that keeps a
  `pidfd_getfd` copy of the dying daemon's cache-lock descriptor, so the
  gap is open on an idle host, and replaces the 200-cycle loop) and 3
  (one `InstanceLock` type for the startup check and the helper's wait)
  went to the 26.46 protocol agent, with kernel-facts probes. Idea 1 is
  a new 12.x step, owner dcfs-protocol: model a crash as releasing each
  resource (cache lock, helper lock, FUSE connection) in its own step, in
  any order, interleaved with other processes; invariant: when the helper
  has returned, a new instance can take every lock it needs. TLC should
  find the 26.46 gap on today's design and pass on the fix. Other ideas
  for later: systematic exploration of the exit path in 25.79's
  deterministic simulation; the mount names the lock holder (pid, exiting
  or not) when it refuses.
- Why CI missed it: no CI job creates host CPU contention; `DCFS_NOISY`
  gives two vCPUs and default writeback, not host pressure. Proposal for
  russ: a `DCFS_HOST_LOAD` knob in `run-qemu.sh` (bounded busy loops,
  pressure recorded, a self-check with a pressure floor), and the weekly
  noisy job runs `crashed_daemon_test` and `mount_dcfs_test` with it.
- New load-dependent failures seen at 64 busy loops (4 of 12
  `mount_dcfs_test` runs), each needing its own step:
  `daemon-late-failure-reported` and `refuses-sync-interval-inf` (the
  daemon still in its exit sequence when `nothing_left` ran; inferred),
  `daemon-logs-to-syslog` twice (no start line; not investigated).
- Dispatch ledger rows: 26.46 investigation; 26.46 fix; the model trial
  (kit builder Sonnet high, survey Sonnet medium, about 70 candidate
  runs, scorer Opus high), costs from `runs/runs.tsv` and OpenCode's
  stats endpoint.
- Log entries: OPENCODE.md and `.opencode/` (russ, 2026-10-21: separate
  place, so moving back to Claude Code needs no edits); the $200
  Anthropic grant and russ's "use all models from all providers that
  work" and "any free model"; the model trial and its tiers, decomposed
  prompts and fallbacks (russ, 2026-10-21).
- repo_shape.py checks only tracked files, so an untracked new file
  passes until committed (found when `1e78c266` broke it). A step to
  consider: check the index plus untracked files, or document it.
- Free-model daily cap hit on 2026-10-21 about 21:25 PT: the trial
  scripts (`~/.cache/dcfs-trial/run_*.sh`) kept starting runs for every
  free model after it, 231 failed runs in all (russ noticed). The scripts
  now stop on the first failure and stop all free models on a usage-limit
  error; failed runs are cleared, never scored. Free models' decomposed
  and full-brief results are partial until the cap resets.
- Trial worktrees to remove afterwards: lane-6 `/tmp/opencode/model-trial/t1-12.24`,
  lane-1 `/tmp/opencode/model-trial/t1-25.52-slice2` and
  `/tmp/opencode/model-trial/wt/*`.
