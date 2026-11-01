# Mission Control: two views (design note, 2026-11-01)

russ (2026-11-01): "It's got way too much information, most of it stale or
irrelevant. I really just want to know two things: how are we doing now (work,
quota, etc. a zoomed in view) and what work remains (a zoomed out view)."

Rule for every panel: it answers one of the two questions from live data, or
it is deleted. A number older than its refresh budget shows STALE or is not
shown. Proposed by foreman-11; approved by russ, 2026-11-01, with the answers
under "Decisions" below.

## Today

`tools/agents/dashboard.py` collects 24 sections into state.json (about 3,900
lines) and renders about 30 panels, among them followups, lanes, foremen
(77 rows, mostly dead runs), servers, credit, merged, findings, ledger, chains,
fit, cost, share, plan, picks, working, next, landed and milestones.

## View 1: NOW (one screen, live)

One header line: last liveness check and its age (STALE after 3 h), then:

- **Foremen**: per foreman, its state (active, quiet, paused, retired), what
  it is on (effort, run or branch) and its last activity. From liveness.json
  (F377), handoff mtimes, session turn logs and live foreman.py runs.
- **Running**: live runs only (step, model, lane, age), from the process list
  and the run dirs.
- **Merged**: the last 10 merges to main (hash, subject, age), from git log.
- **Needs russ / blocked**: open escalations, rows waiting on russ, a red
  main, a lane parked without a keep-ref. From liveness.json, followups.tsv
  and red_main.json.
- **Quota**: per pool, percent used, percent elapsed, on or off plan and the
  projection at reset (recent rate and whole week), from quota_reading.py,
  which reports percent used and UTC resets throughout.
- **Burn-rate graphs** (kept from the old page, russ likes them): per pool,
  percent used over time against the on-plan line to the reset.
- **Health**: Yubaba, NVIDIA and OpenCode up or down, and CPU load, from the
  scheduled check.

Sketch:

    NOW  checked 18:41Z (12 min ago)            main clean  load 3.1
    Foremen   5 active  tools/agents land      7 quiet 4h  P6-1
              8 active  sqlite-regime          9 active    P2-S3b
              10 paused until 11-06            11 active   dashboard views
    Running   P2-S3b-fix2 nvidia lane-4 12m    F377 yubaba lane-14 9m
    Merged    7fabecf5 quota_reading disabled (1h) ...
    Needs russ  (none)   |   blocked: (none)
    Quota   Claude week  56% used / 24% elapsed  proj 138%  OFF
            Gemini week  30% / 24%  proj 125%    watch
            agy C/G 100% (resets 11-07)  Argon 79%  Plus 100%  Go 100%

## View 2: REMAINS (zoomed out, from open rows)

One table, one row per effort, including backlogs with no foreman:

- tools/agents (foreman-5): open rows, oldest, its next row.
- P6 rename (foreman-7): blocked on the product moratorium F297.
- product backlog (no foreman): 13 rows, until F297 exits with the P6 trial.
- style-matcher, test-speed, clang-tooling, orchestrator-process and
  main-runner backlogs (no foreman): rows and oldest, "future effort".
- dedup (foreman-12): 3 rows (F23, F57, F132), starts after the 11-06 reset.

Columns for each: owner, open rows, oldest row, next step or what blocks it.
Each row expands to its open row ids and one-line subjects from
docs/plan/followups.tsv (status open, grouped by the owner or backlog field).
A "done when" line comes from the effort's plan phase file where one exists;
where none exists the row says "no end defined".

## Deleted

Servers (merged into Health), credit (a Quota line if a credit pool is in
use), ledger, chains, fit, cost, share, plan, picks, findings, working, next,
titles, milestones, landed (replaced by Merged) and the foremen run list. Each
can come back as a link to its own page if russ misses it, not on the front.

## Build

1. F377 liveness collector and file (running), feeds Foremen, Needs russ and
   the header.
2. NOW view: collectors for Running, Merged, Quota, Health from the sources
   above; delete the other NOW-side panels.
3. REMAINS view: followups.tsv grouped by owner or backlog.
4. Delete the unused collectors and their tests; the page stays one file, no
   network, no timer.
Free-route workers, test first (host Python tests, then the gate).
## Decisions (russ, 2026-11-01)

- Merged: the last 24 hours, and never fewer than the 5 most recent, so a
  quiet stretch still shows something.
- REMAINS shows the past week's closed rows as a count per effort, e.g.
  "-6 this week".
- No second page: the deleted panels are deleted; git keeps the code.
- Quota burn-rate graphs stay in NOW, moved from the old page.
