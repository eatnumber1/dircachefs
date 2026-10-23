# Mission Control, second design (for 25.94)

Things I found while reading that are worth acting on now:
- **Haiku requests ran on Sonnet.** Ledger rows 4ca65706 and 824bc413 asked for
  `haiku` but ran `claude-sonnet-5-5`. The notes say this oddity did not
  reproduce; today it did.
- **OpenCode's stats don't match the recorded credit stop.** They show $282.88
  of Anthropic spend since 2026-10-22T02:52Z, against the recorded stop at
  $188.29.
- **Two chains lead with the paused credit.** In russ's chain file, the
  mechanical and reviewer chains still start with `anthropic/*`, although that
  credit is stopped until 2026-11-07.

## Context

The old dashboard was a claude.ai artifact. Claude Code hooks wrote its datasets
and a Haiku subagent uploaded them. OpenCode has no Artifact tool and no Stop
hook, so russ has had no dashboard since the move
(`docs/plan/orchestrator.md:217-218`). Work now runs through about ten pools,
each with its own meter and reset, and through foremen as well as subagents. The
dashboard has to answer different questions than it did.

Paths are repo-relative unless they start with `~`. Line numbers without a file
name are in `tools/agents/dashboard_lanes.py`. "Unverified" marks anything I did
not check against code or a live run.

## 1. Inventory of the old dashboard

Page: https://claude.ai/artifact/EVypNNcogbNcxzRjBYp8rK (SKILL.md:8). Datasets:
`~/.cache/dcfs-dashboard/NAME.json`.

| Dataset / panel | Fields | Source | Refresh |
|---|---|---|---|
| `lanes` (table) | lane, step, agent, model, effort, state; an "orchestrator" row from `config.json` | `build_rows` (1007-1074): the lane branch (951), `running.json` from the Agent hook (922-948), agy processes in `/proc` (971-1004), overrides in `lane_states.json` | Agent, SendMessage, SubagentStop and Stop hooks (`.claude/settings.local.json:15-59`) |
| `quota` | pool, used_pct, resets for 7 pools (355-363) | `claude_usage.py` and `agy -p /usage`, parsed at 467-542 | in the background, at most hourly from Stop (1788-1804), russ's timer exception (log.md:4032-4036); stale after 6 h (log.md:3986) |
| `budget` (chart) | when, label, target, actual (Claude week %) | actual from `quota()` (714-734); targets written by hand | with `quota` |
| `ci` | run, workflow, commit, result, trigger, started | `gh run list --limit 12` (745-772) | when origin/main moves or a run is unfinished (775-786) |
| `sloc` ("Code size") | area x language -> sloc | `git ls-files` and its own counter (191-317) | when HEAD moves (320-343); russ asked for it (log.md:3860-3863) |
| `questions` ("Questions for you") | status, recommendation, ruling | edited by hand, never tracked (SKILL.md:43-44) | by hand; "the place russ looks" (process.md:652-656) |
| `plan` ("Plan steps in order") | step, phase, title, state, evidence | a census made by hand (log.md:3483-3489) | stale since 2026-10-17 (25-style-convergence.md:2420-2428); never uploaded (25.59) |
| milestones, landed, steps | fields unverified | snapshots written by hand | at merges (handoff-2026-10-17.md:66-73; process.md:259-266) |
| "Last updated" | newest `updated.at` | the page itself (25-style-convergence.md:2426-2428) | on upload |

**How a refresh worked.** The hooks worked out what was new (`dataset_ask`
1084-1110, `lanes_material_changed` 806-846). The orchestrator then sent a Haiku
uploader (process.md:252-266). The uploader published the assets, made one
`ArtifactData` batch and ran `mark-uploaded` (SKILL.md:20-42).

**What it cost:**
- Every refresh was a subagent turn that re-read context, so refreshes were
  capped at one per turn (process.md:266-268).
- The uploader's own dispatch looked like lane news. That loop was patched at
  930-935 and is still flagged in SKILL.md:49-50.
- A permission classifier sometimes denied uploads as "[Data Exfiltration]"
  (handoff-2026-10-19b.md:88).
- A parser bug recorded the Claude meter as 0%, which had to be fixed by hand
  (SKILL.md:14-19).
- A blocking Stop hook forced 30 or more extra turns in one day
  (25-style-convergence.md:2441-2443).
- Panels went stale exactly when they mattered (log.md:3981-3986).

**What russ's recorded preferences say mattered:**
- **Quota pacing, above all.**
  - "unspent Claude quota is wasted money" (process.md:855-856).
  - agy spent fully every week (process.md:663).
  - Live readings, never the hourly snapshot (process.md:862-868).
- **Questions in one place** he does not have to scroll for
  (process.md:643-656).
- **SLOC counts.**
- **A "last updated" tag** instead of reports about uploads (memory:
  quiet-dashboard-updates).
- **Uploads delegated**, not done by the orchestrator (process.md:254-258).
- **The private dashboard kept** when STATUS.md was deleted (log.md:3403-3405).

**Blind spots today:**
- `lanes.json` has no lane-1 or lane-2. `lanes_root` is only the new root (137),
  and those two lanes are still in `~/Sources/dircachefs-lanes/`.
- `running.json` still lists Claude Code agents from 2026-10-21.
- Foreman runs are not shown at all.

## 2. What russ needs to see, ranked

1. **Is every pool on track before its reset, and which pool should the next job
   draw from?**
   - The pools: Max, agy's Gemini, Argon and Claude/GPT pools, Go (monthly, with
     5-hour and weekly caps), Cloudflare's daily neurons, and the free tier's
     daily cap.
   - The goals: spend each subscription fully (OPENCODE.local.md:13,17), and
     follow the cost order free, then yubaba, then subscriptions, then paid
     (orchestrator.md:159-165).
2. **What waits on russ?** Open questions with their provisional rulings,
   approvals (such as the busybox blob, opencode-pending:83), branches awaiting
   his review, and permission denials.
3. **What is each lane and each foreman doing?**
   - Step, branch, backend, model and effort, time running, last activity.
   - Which ones are finished but unmerged, and which are dead.
4. **Are the free and local servers busy?**
   - yubaba, totoro and nvidia, with how long each has been idle.
   - Was today's free cap used, and on models yubaba cannot run
     (orchestrator.md:163-165)?
5. **Is the paid credit safe?** Anthropic spend against "a little short of $200"
   by 2026-11-07, read from OpenCode's stats, not the Console
   (OPENCODE.local.md:12).
6. **What merged today?** Is main ahead of origin, and is the last CI run green?
7. **Review and ledger health.** Findings without an outcome, today's cost per
   step, and anomalies.
   - One anomaly is live: ledger rows 4ca65706 and 824bc413 asked for `haiku`
     and ran `claude-sonnet-5-5`.
   - The `model` column records the model that actually ran
     (foreman.py:1133-1135).
   - This is the 25.87 oddity that opencode-pending:210-213 says did not
     reproduce.
8. **Chain health.** Does a role's chain lead with a paused pool?
   - Today `dcfs-mechanical` and `dcfs-reviewer` lead with `anthropic/*`
     (`model_chain.py show`), while the credit is stopped until 2026-11-07
     (opencode-pending:188-189).
   - The `[providers]` table also leaves out totoro, nvidia, Go and Cloudflare
     (`~/.config/dcfs/model_chains.toml:4-6`).
9. **Low priority:** model-trial progress
   (`~/.cache/dcfs-trial/scores-pending.md`) and SLOC.

## 3. Design

### Where it lives

**One static file**, `~/.cache/dcfs-dashboard/index.html`, opened as a
bookmarked `file://` URL. `dashboard.py show` prints the same state as text, for
the terminal and for the orchestrator.

Why the other candidates lose:
- **A local web server** is a long-lived listener. It also cannot be fresh on
  each request: the Claude meter takes up to 90 s
  (`tools/agents/README.md:41-60`), and agy has timed out at 120 s
  (`quota.log`).
- **A terminal-only view** has no at-a-glance page.
- **An OpenCode command** only triggers a refresh. It probably costs model
  tokens on every run (unverified).
- **The static file** publishes nothing, needs no root, and leaves no process
  running.

The page has no `<meta refresh>` and no JS interval: either would be a timer in
checked-in code (style.md:1626, 1676-1682). It shows when it was generated and
how old each reading is, and russ reloads it himself.

### Refresh

`python3 -I tools/agents/dashboard.py refresh` collects everything, writes
`state.json` and renders the page. It holds the same flock as
`dashboard_lanes.lock` (1861-1871) and writes with `write_atomic` (177-188). The
fast collectors (files, `/proc`, git, `opencode api`) take seconds.

The two slow meters are read only when needed:
1. **A recent foreman reading comes first.** Foreman reads the meters live
   around every job, and the file's modification time is the reading time
   (`foreman-runs/*/usage.{before,after}`, foreman.py:438-534).
2. **Otherwise, one background read.** Only when no reading is younger than one
   hour does `refresh` launch one detached read (the `launch_reader` pattern,
   1756-1775). That read re-renders the page and exits. This is the same
   approved exception as before, with russ's words quoted at the check as at
   1788-1790.

Who runs `refresh`:
- **The orchestrator**, at the end of each turn. This replaces the Stop-hook row
  in orchestrator.md:217.
- **Foreman**, at the end of each run: the end of a run is the event.
- **russ**, by hand.
- **Slice B only:** an OpenCode plugin on session idle, if plugins can run a
  command without spending model tokens (unverified).

### Configuration

The pools are configured outside the repository, so the repository names no
account (orchestrator.md:54-60). The file is `~/.config/dcfs/pools.toml`, or the
path in `$DCFS_POOLS`. The example goes in
`tools/agents/testdata/pools.example.toml`.

Each pool has:
- `kind`: `weekly`, `monthly`, `daily`, `credit`, `uncapped` or `local`.
- `meter`: `claude_usage`, `agy`, `opencode_cost` (with a provider or model
  glob), `availability_mark` or `server`.
- Its reset rule or period start, its target, and its caps (Go: `cap_5h = 20`,
  `cap_week = 50`).
- For Cloudflare, a `neurons_per_mtok` table, because prices change
  (orchestrator.md:89-91).

### Data model

One writer produces `state.json`:

```
{"generated", "errors": [..],
 "pools":   [{name, kind, used, limit, unit, window_start, resets, read_at,
              source, status, projected, need_per_day, note}],
 "servers": [{name, busy, idle_since, sessions_in_flight, read_at}],
 "lanes":   [{lane, path, branch, step, ahead, dirty, state, workers:
              [{kind: foreman|opencode|agy, step, backend, model, effort,
                mode, pid, started, last_activity, out_dir}]}],
 "foremen": [{run, step, running, duration_s, cost_usd, meter_before,
              meter_after, error}],
 "waiting": [{kind: question|approval|review|denial, id, text,
              provisional, since, where}],
 "merged_today": [{commit, step, subject}], "main": {ahead_of_origin},
 "ci": [as today], "findings": {open, by_severity},
 "ledger_today": [{step, model, cost_usd, anomaly}],
 "chains": [{role, first_available, warning}]}
```

When a collector fails, its section keeps the previous value, marked stale, and
the failure adds one line to `errors`. Nothing is retried (style.md 1.12).

### Collectors, and what each reuses

- **Max:**
  - `parse_claude_usage` (467-503) over foreman's newest reading, or
    `claude_usage.py` when there is none.
  - The guard against a falling weekly reading is `drop_regressions` /
    `week_reading_ok` (618-652).
  - A second figure, Max spend at list price, sums `cost_usd` from
    `foreman-runs/*/tokens.json`. This is needed because the meter rounds: it
    read 0% both before and after 25.93's $2.82 job.
- **agy:** `parse_agy_usage` (506-542).
- **Credit, Go, Cloudflare and Google:**
  - Per-model cost and tokens come from
    `opencode api get /api/experimental/session/stats`, written to a file
    (OPENCODE.local.md:23-24).
  - Its `range` is not a billing period. It starts 2026-10-22T02:52Z, ignores a
    `from` parameter, and shows anthropic at $282.88 against the recorded stop
    at $188.29.
  - So the tool either keeps a baseline per period (the cost at the period
    start), or sums the pages of `/api/session` (each session has `cost` and
    `time`, paged by `cursor`).
  - Which one is right is unverified; slice B reconciles it.
- **Free tier and Go caps:** the marks in
  `~/.cache/dcfs/model_availability.json`.
- **Servers:**
  - Busy means an OpenCode session on yubaba, totoro or nvidia with no `outcome`
    and a `time.updated` that keeps advancing.
  - llama.cpp's `/health` answers without a key. `/slots` returns 401 without
    one (I probed both today).
  - Reading the key from `~/.config/opencode/opencode.json`, never logging it,
    would give the exact slot state (unverified).
- **Lanes:**
  - Both lane roots, as a list in the config, read with `lane_branch` (951-964).
  - Foremen come from `/proc` command lines, by generalising `agy_processes`
    (971-1004). The arguments are `foreman.py STEP LANE ...` with `--out`,
    `--backend` and `--model`. agy processes are found as now.
  - OpenCode subagents are sessions with a `parentID` whose `location.directory`
    is the lane.
  - A run directory with no `summary.md` and no live process is reported as
    **dead**.
- **Merged today:** `git log --first-parent main --since=midnight` and
  `rev-list --count origin/main..main`. CI goes through `read_ci` (745-772),
  unchanged.
- **Waiting on russ:**
  - A new tracked file, `docs/plan/questions.tsv` (id, date, kind, text,
    provisional, status), which the clerk appends to.
  - Today the questions are scattered through the notes
    (opencode-pending:58-61), and AGENTS.md says the repository is the notebook.
  - A branch ahead of main with no worker shows as "awaiting review or merge".
- **Findings and ledger:**
  - `review-findings.tsv` rows with an empty outcome
    (`review_findings.parse_finding_line`, line 66).
  - Today's ledger rows, flagging a requested model that differs from the one
    that ran, and a "running" verdict older than a day.

### How "on track" is computed

Terms:
- `u` is the fraction used and `T` is the target.
- The window is `[s, r)`: for a weekly pool `s = r - 7 d`; for a daily pool it
  runs from UTC midnight; for monthly and credit pools it is the configured
  period.
- The pace is the slope of the pool's own readings over the last 24 h (a
  per-pool version of the `budget.json` history). With too few readings, the
  pace is `u / elapsed`.
- `projected = u + pace x (r - now)`, and `need_per_day = (T - u) / days_left`.

Status by kind of pool:

| Pool | Status | When | Shown with it |
|---|---|---|---|
| Spend-fully (T = 95% by default, process.md:877) | **under** | `projected < T - 10` | the spare left to place |
|  | **over** | `projected > 100` | when it runs dry: `(1 - u) / pace` |
|  | **on track** | otherwise | |
| Go | **cannot finish** | the most it can still spend, `min(1 - u, cap_week x weeks_left, ...)`, is below `T - u` | shown early enough to act on |
| Paid credit (inverted) | **ok** | at or below its configured ceiling ($195) | |
|  | **near** | within $10 of the ceiling | |
|  | **paused** | a mark or the config says so | |
| Daily free | **spent** | today's cap mark exists | |
|  | **unused** | no cap mark yet today | hours left until UTC midnight |
| Local and uncapped | busy or idle | always | for how long; idle shows red while a role it leads has work (yubaba leads clerk and survey) |

### Panels, in rank order

1. **Pools:** a bar of used against time elapsed, the status, the reset in local
   time, and how old the reading is.
2. **Waiting on russ.**
3. **Lanes and foremen.**
4. **Servers.**
5. **Paid credit.**
6. **Merged today**, with main's state and CI.
7. **Findings and ledger.**
8. **Chains.**

SLOC and the error list go in the footer.

### What to drop from the old design

- **The artifact upload and everything built for it:** the uploaded copies, the
  digests and `mark-uploaded` (794-889, 1821-1855), `dataset_ask` and
  `upload_context` (1084-1123), and the upload skill.
- **`running.json`, `finished.json` and the orchestrator row:** the OpenCode
  sessions API replaces them.
- **Budget targets written by hand:** the target is now computed.
- **The `plan`, `milestones`, `landed` and `steps` snapshots:** "merged today"
  replaces them. A plan census comes back only with the generator in 25.47 item
  7.

The Claude Code hooks stay, because they also keep the ledger, so going back to
Claude Code needs no edits (orchestrator.md:49-52).

## 4. Build plan

One step, **25.94** (the step this run was dispatched under), in two slices.

Both slices are test-first. The tests are host `py_test` targets with
`size = "small"` and `HOST_ONLY_COMPATIBLE` (`tools/agents/BUILD.bazel:24-31`).
The fixtures inject the clock, the command runner, and a fake `/proc` and cache
tree, as `dashboard_lanes_test.py` does (`Fixture`, line 34).

### 25.94a, the first slice: pools on track and lanes, in the terminal

**New files:**
- `tools/agents/dashboard.py`, containing:
  - collectors for Max, agy, the availability marks, both lane roots with their
    foreman, agy and OpenCode workers, and foreman runs;
  - the on-track math;
  - the `refresh` and `show` commands.
- `dashboard_test.py`.
- `testdata/pools.example.toml`.
- Recorded fixtures: OpenCode sessions, agy `/usage` output, and a foreman run
  tree.

**Edits:**
- BUILD targets.
- A README section.
- The row at orchestrator.md:217.
- The meter parsers and `lane_branch` imported from `dashboard_lanes.py`, or
  moved to a shared module; never copied.

**Failing tests first:**
- the status at window edges: a reset that just passed, a zero-length window, no
  readings;
- Go's "cannot finish";
- a falling weekly reading refused;
- both lane roots read;
- a dead foreman run reported;
- a failed collector keeping its old section and adding an error.

**Done when** `show` lists lane-1 to lane-8 and the running foremen, and gives
every configured pool a status.

### 25.94b: the page and the rest

- **The HTML renderer**, with stdlib `string.Template`. The only JS computes the
  reading ages once on load.
- **The OpenCode-cost pools**, with baselines, reconciled against the $188.29
  record.
- **The servers' busy state.**
- **`questions.tsv` and the waiting panel.** A question file in the repository
  is a process change, so russ rules on it first.
- **Findings, ledger anomalies and chain warnings.**
- **Foreman calling `refresh`** at the end of each run.
- **The idle plugin**, if it is verified.
- **The upload skill retired.** Deleting it needs russ's OK.
- **Tests:** golden HTML for a fixture state, baselines across a period reset,
  and the haiku -> sonnet anomaly flagged.

### Verification

- `bazel test //tools/agents:dashboard_test` and
  `bazel test --config=fast //tools/...` (AGENTS.md).
- One real `refresh` on russ's machine, checked by hand against
  `model_chain.py show`, `agy -p /usage` and the stats file.


## Orchestrator's rulings (2026-10-23)

These override the design above. russ's request, 2026-10-23: "Since moving
away from Claude Code I don't have the dashboard anymore. Can you make me a
replacement? Maybe take a second thought through its entire design"; and:
"I'd like to see 'ops' stuff like credit spend, what lanes are busy, etc.,
but also a 'product' view like what's being worked on, what's upcoming, what
landed recently, how far we are from various milestones".

1. **Two views on one page and in `show`.**
   - **Ops**: the design's panels: pools on track, waiting on russ, lanes
     and foremen, servers, paid credit, merged, findings and ledger,
     chains.
   - **Product**:
     - what is being worked on: each lane's step with its plan heading;
     - what is next: the queue in `docs/plan/README.md`, meaning the
       milestone table's step lists and the numbered queue;
     - what landed in the last 7 days: first-parent merges on main grouped
       by step;
     - progress toward each milestone: from the README's milestone table,
       the steps marked done against the total listed, with the gate text.
   - The README is parsed. If its shape makes a field unreliable, the panel
     says so instead of guessing.
2. **`docs/plan/questions.tsv` is adopted** (id, date, kind, text,
   provisional, status), with a header and a test that parses it. It is
   seeded with no rows.
3. **The old upload skill and `dashboard_lanes.py`'s upload code stay.**
   Nothing is deleted. The OpenCode idle plugin is skipped.
4. **This file** is the design with these rulings appended, and the plan
   entry is `## 25.94` at the end of
   `docs/plan/phases/25-style-convergence.md`.

