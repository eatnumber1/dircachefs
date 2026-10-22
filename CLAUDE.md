@AGENTS.md

# Claude Code notes

Claude-specific additions to `AGENTS.md` (which applies to every agent and
contributor).

## Orchestration

The orchestrator (the session the maintainer talks to, which dispatches
and merges steps) reads `docs/plan/orchestrator.md` and the root
`*.local.md` files at the start of every session. Workers and subagents
read neither.

## Working on russ's machine

- <a id="rule-repo-is-the-notebook"></a>
  Do the work in this repository: plan, notes and logs go under
  `docs/plan/`, not in session scratch space or personal memory.
- <a id="rule-no-worktree-isolation"></a>
  Lane checkouts for agents: `~/Sources/dircachefs/lanes/lane-N`
  (N = 1 to 8, gitignored; `docs/plan/process.md`). Do not use the agent
  tool's `isolation: "worktree"`: it resolved to the home-directory
  dotfiles repository on this machine and triggered ssh prompts.
- Run Bazel with access to `/dev/kvm` and `bazel shutdown` first when
  switching: see the process index (`docs/rules/index-process.md`, "Running
  Bazel").
- <a id="rule-no-polling-loops"></a>
  Polling loops are only banned in checked-in code. Agents may use polling
  loops while working on a change (russ's words). What stays forbidden is
  leaving an orphaned background loop: one that outlives its run, or whose
  pattern matches its own command line (`while pgrep -f ...; do sleep`,
  `until grep -q MARKER log; do sleep`), since the marker never arrives once
  the run it waits for dies. About 90 such orphans were found on 2026-10-07.
- <a id="rule-no-pkill-self"></a>
  Never `pkill -f` / `pgrep -f` with a pattern that also appears in your
  own command line: it matches (and kills) your own shell. Prefer
  `pgrep -f '^bazel\(name\)'` anchored patterns or kill by PID.
- <a id="rule-cd-into-lane"></a>
  Agents' shells start in the main checkout. An agent must `cd` into its
  lane at the start of every command; a forgotten `cd` once left a
  downloaded fakeroot source tree in the main checkout (2026-10-05). A Bazel
  command run from the main checkout starts a server there and builds the
  wrong tree (2026-10-06).
- <a id="rule-docker-is-production"></a>
  **Docker on this machine is production** (russ, 2026-10-06). Never stop,
  restart, remove, prune or modify containers, images, volumes or networks
  you did not create; never run `docker system prune`, `docker container
  prune`, `docker image prune`, `docker volume prune`, `docker network
  prune`, `docker rm/rmi` on anything not ours, or change the daemon's
  configuration. Containers we start (e.g. `act` jobs) carry a label
  (`--label dcfs.owner=act`) and `--rm`; clean up only by that label.
- The shell is zsh with `noclobber` (`docs/plan/process.md`, "zsh with
  `noclobber`").
- <a id="rule-commit-to-main"></a>
  Commit to `main` at sensible points without asking (russ, 2026-10-05);
  subagents commit on their step branches. Never push.
- Never lower the coverage baseline (`AGENTS.md`, "Always").
