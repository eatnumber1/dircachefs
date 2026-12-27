# Durable state outside the repository, and a cold boot (F398, 2026-11-04)

russ, 2026-11-04: "Doesn't putting foreman prompts outside the repo violate the
cold-boot requirement for our project? A clean checkout of the repo should be
able to get back to the current state." This note is the catalog and the plan;
nothing has moved. Every count below was read on 2026-11-04.

## 1. The catalog, by kind

| Kind | Where | Size | Who depends on it (evidence) |
|---|---|---|---|
| Foreman briefs | `~/.cache/dcfs/foreman-prompts/` | 653 files, 3.6 MB | Past step prompts and the live briefs of foreman-5 to 13; `docs/plan/notes/foreman-2-handoff-2026-10-24.md` cites `so2-*.md` there. `docs/plan/notes/foreman-prompts-2026-10-23/` is the earlier precedent of committing them. |
| Foreman handoffs | `~/.cache/dcfs/foreman-N.handoff.md` | 13 files | A foreman's successor reads it first: it holds the state no commit has. |
| Main's log and handoffs | `~/.cache/dcfs/main-state-*.md`, `main-handoff-*.md` | 5 files | The orchestrator's resume point. |
| Routing config | `~/.config/dcfs/model_chains.toml`, `pools.toml`, `cloudflare.toml` | 456 KB with 50 `.bak-*` copies | `tools/agents/model_chain.py` and the dashboard read them (`tools/agents/README.md`, "Model chains"); the comments carry the routing evidence. `model_chains.toml` and `pools.toml` hold no secret (the words "key" and "token" occur only in comments); `cloudflare.toml` holds an account id and an API token and stays local. |
| Wake and cron | `~/.config/dcfs/wake-orchestrator.sh`, `crontab` (5 dcfs lines) | small | Cron wakes the orchestrator at a date, runs the cf_daily trial, the nightly sweeps and the foreman-11 liveness line. |
| Screen answer keys | `~/.cache/dcfs/screen-keys/`, `~/.local/state/dcfs-trial-keys` | 661 files, 39 MB | Cited by `docs/plan/notes/model-trial-2026-10-21/README.md` and `deciding-reviewer-shadow-2026-10-26.md`: out of the candidates' reach by design. |
| Merge evidence | `~/.cache/dcfs-dashboard/review/` (117), `premerge/` (371) | 5.8 MB in all | `review_verdict.py` and `land.py` refuse a branch with no record for its tree: a lost record is a re-review. |
| Ledgers | `~/.cache/dcfs-dashboard/dispatch_ledger.tsv`, `f_numbers.issued`, `credit_history.json`, `lanes.json` | small | F-number allocation and the dispatch history; losing `f_numbers.issued` re-issues numbers. |
| Foreman sessions | `~/.cache/dcfs/foreman-N.session.json*` | per foreman | A resumable CLI session id, an inbox and a turn log. |
| Scratch that became durable | `~/.cache/dcfs/{designs,drafts,evidence,f10,f289,24.8-wip,...}` | | Cited by rows and notes; scratch until something durable cites it. |
| Not state | `bazel-cache-xfs.img`, `embeddings-*.bundle`, `*.log` | most of the 204 GB | Caches; rebuilt. |

## 2. A home for each kind

- **Live foreman briefs** go into the repository, in the effort's directory
  (`docs/plan/efforts/NAME/`): a `briefs/` directory of the briefs that are
  still live. Handoffs stay local and private (russ, 2026-11-04: "Foreman
  handoffs should stay private."), so each brief must restart its foreman
  from nothing, and the foreman refreshes it at each milestone.
  Past step prompts that nothing cites are scratch and stay local.
- **Chains and pools** become repo config (`tools/agents/config/`), with the
  machine-specific values (a provider's account, a path) in a local overlay the
  loader merges; the `.bak-*` copies are what git is for and go.
- **Cron** becomes a checked-in table (`tools/agents/cron.tsv`) and a tool that
  installs it (`crontab` from the table, idempotent, one marker comment per
  line); `wake-orchestrator.sh` becomes a checked-in script or a Python tool
  (F445 is that row).
- **Merge evidence** stays local with a reason: a record is keyed by a tree and
  is re-derivable by a re-review, so it is a cache of work, not state. What the
  repo must carry is what it proves: each landed commit already has a
  `Reviewed-By:` trailer.
- **Ledgers**: `f_numbers.issued` is derivable from `docs/plan/followups.tsv`
  (the highest id plus the unmerged branches' rows), so the tool reads the
  repository first and the local file only as a reservation list.
- **Sessions** stay local (a session id means nothing on another machine) and
  are re-created by the cold-boot steps from the brief.
- **Frequently changing state** (handoffs, Main's log) stays local and
  private (russ, 2026-11-04); only the briefs, refreshed at milestones, are
  checked in.

## 3. The answer keys: blind and recoverable

The lane sandbox (`tools/agents/README.md`, "lane_sandbox_launcher") puts a
tmpfs on HOME and binds back only the lane, the Bazel caches, the gate slots
and what the caller lists. So a key outside HOME and the lane is out of a
candidate's view today, and a key in the repository is in every lane's
checkout and in every clone's history: not blind. Options, none chosen:

1. A second private repository (for example `dcfs-private`, cloned at a path
   the sandbox does not bind), holding the keys and, if russ wants, the
   secrets-free parts of the routing overlay. Blind (the sandbox hides it) and
   recoverable (it has a remote). The cold boot clones it when its remote is
   reachable and says what is missing when it is not.
2. Keys encrypted in the repository, decrypted by a key that only russ holds
   (age or gpg): recoverable from any clone, blind to anyone without the key;
   it costs a key to keep and a decrypt step in the scorer.
3. Today's layout plus an off-machine backup: no change to the model, but
   the repository still cannot cold boot a scoring run.

Decided (russ, 2026-11-04): "The keys MUST NOT leave this machine. That
part can live outside the machine. A cold-boot will require providing its
own keys. For where the screen answer keys live, treat those as keys as
well. They stay on this machine, for now. I'll probably move them to a
separate repo at some point, but not now." (Reading:) so option 3
without the off-machine backup of the keys: the keys stay here, and a cold
boot is given its own; the separate repository is row F635. The rule is
[keys stay on this machine](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/keys-stay-on-this-machine.md).

## 4. The cold-boot test

`//tools/agents:cold_boot_test` (host-only, no root, no kernel): clone the
repository at HEAD into an empty directory, set HOME to another empty one, run
the steps that a `docs/cold-boot.md` will document with the moves (install the
cron table, load the config, create a foreman's session from its brief), and
check that (a) the foreman's brief and effort state are the checked-in ones,
(b) `model_chain.py pick` answers from the checked-in chains, (c) nothing read
a path outside the clone and the new HOME (an `strace -f -e trace=openat` list
filtered to the old HOME is empty). It lands before the moves, red; it stays
red until the last slice its checks depend on (the briefs, slice 3; the
chains, slice 4; the cron table, slice 5) has landed, and is green then.

## 5. Slices, in order

1. This note, reviewed, landed; russ's answers on sections 2 and 3.
2. The test, red, with the documented steps as a script that fails on the first
   missing file.
3. Briefs into the efforts (the live ones; a tool that lists what is live).
4. Chains and pools as repo config with the local overlay.
5. The cron table and its installer (with F445).
6. The keys' home, after russ.
7. Frequently changing state: the milestone commit tool.
