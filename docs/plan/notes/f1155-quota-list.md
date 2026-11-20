# F1155: every quota reading has a pool, and every pool a reading

Row: `docs/plan/followups/F1155.tsv`. Branch `f1155-quota-list`.
The readings are `~/.cache/dcfs-dashboard/quota.json` as read at 2026-11-20
12:38Z (captured whole in `captures/quota-json.log`) and the pool names of
`pools_history.json` (`captures/history-pools.log`, read at 12:44:02Z; its
header's date is 04:44:02-08:00). The local pools file,
`~/.config/dcfs/pools.toml`, was not read: the local pools in the list below
are the ones `pools_history.json` records rows for, plus the four that the
row's item 3 names. The edits to the local pools file (the last
section) are written against that list.

## How a pool finds its reading

Admission judges a pool by the rows of `pools_history.json` whose `pool` is
the pool's own `name` (`admission.pool_readings`, `admission.DEFAULT_HISTORY`).
The dashboard writes those rows (`dashboard.collect_pools`):

- A pool whose meter is in `dashboard.USAGE_METERS` gets the `quota.json` row
  named by its `reading` key (`dashboard.newest_reading`).
- A pool with `meter = "opencode_go"` gets its `window` from the Go console
  directly (`dashboard.go_reading`).
- A credit (`deepseek_balance`, `opencode_cost`) has a balance or a cost of
  its own (`dashboard.deepseek_reading`, `dashboard.credit_reading`). It writes
  no history row, and admission does not pace it: `credit` is not in
  `admission.PACED_KINDS`.
- An `availability_mark` pool has no reading, only a mark.

A row of `quota.json` is therefore matched to a pool by `reading`, or by the
`window` for Go. Matching it by the pool's name is wrong.

## The list

| Reading in quota.json (`dashboard_lanes.POOL_ORDER`) | Pool | Result |
|---|---|---|
| Claude session | Claude session | Named by a pool. The meter is wired, but Claude Code has reported no five-hour window since 2026-11-01, so quota.json has no row; the seed pool has a `no_reading` (finding 3). |
| Claude week | Claude week | Matched |
| Gemini week | Gemini week | Matched |
| Gemini five-hour | Gemini five-hour | Matched |
| agy Claude/GPT week | agy Claude/GPT week | Matched |
| agy Claude/GPT five-hour | agy Claude/GPT five-hour | Matched |
| ChatGPT Plus five-hour | ChatGPT Plus five-hour (local; now also in the seed) | Matched locally; the seed lacked it until this branch |
| ChatGPT Plus week | ChatGPT Plus week (local; now also in the seed) | Matched locally; the seed lacked it until this branch |
| OpenCode Go five-hour | OpenCode Go five-hour (`window = "fiveHour"`) | Matched by window |
| OpenCode Go week | OpenCode Go week (`window = "week"`) | Matched by window |
| OpenCode Go month | OpenCode Go (`window = "month"`) | Matched by window (finding 2: not a gap) |
| Cloudflare Workers AI daily | none | **Gap** (finding 1). The seed now has the pool; the local file needs it (the local edits) |
| MiniMax five-hour | MiniMax five-hour | Matched |
| MiniMax week | MiniMax week | Matched |
| Ollama Pro month | Ollama Pro month | Matched |
| Anthropic API credit | Anthropic API credit | Matched |

| Pool with no quota.json row | Meter | Result |
|---|---|---|
| Gemini 4 Argon week (seed) | agy | Deleted by [F1158](f1158-argon-pool.md), together with all Argon-specific row handling |
| OpenCode free tier | availability_mark | No meter exists. `no_reading` is set in the seed; the local file needs it too |
| DeepSeek credit | deepseek_balance | A meter exists and is wired, as a credit, outside quota.json (finding 3) |
| Yubaba (local only) | availability_mark (the row's list) | No allowance to meter. The local file needs a `no_reading` |

## Findings

### 1. Cloudflare Workers AI daily has no pool

This is a real gap, in both the seed and the local file. No `[[pool]]` named
the row, and no meter could: `dashboard.POOL_METERS` had no Workers AI
meter, so `dashboard.load_pools` refused one. This branch adds the meter
`cloudflare` to `dashboard.USAGE_METERS`. A `daily` pool that a meter reads is
now judged by its window over one day (`dashboard.judge_pool`, and
`dashboard_base.DEFAULT_WINDOW_DAYS["daily"]`), rather than by a mark, and
shows "no reading" when nothing read it, as every other metered pool does. The
seed gains the pool with no `providers`: whether admission accounts for
Workers AI is a choice for the local file (the local edits).

The limit comes from Cloudflare's pricing page, the one
`cloudflare_meter.py` cites in its docstring
(developers.cloudflare.com/workers-ai/platform/pricing/, "Pricing", read
2026-11-20): "Our free allocation allows anyone to use a total of 10,000
Neurons per day at no charge", and "All limits reset daily at 00:00 UTC".
The proposed pool is therefore `kind = "daily"`
(the window is one UTC day) with `target = 95`, the same ceiling foreman
already applies (`foreman.CLOUDFLARE_CEILING_PCT`, in
`foreman.cloudflare_refusal`).

No chain routes to Cloudflare. `tools/agents/config/model_chains.toml` names
`cloudflare-workers-ai` only in `[providers]`, and no role's `models` names
it. The only jobs are Knuth's screens: the dispatch ledger has 77
`cloudflare-workers-ai/@cf/zai-org/glm-4.7-flash` rows, all
`parent=F158`. Today only foreman's meter check holds them. With
`providers = ["cloudflare-workers-ai"]` in the local pool, admission would also:

- account for those jobs against the 95% ceiling (`admission.budget_refusal`);
- hold them to one screen at a time, since no chain draws the pool
  (`admission.screen_refusal`,
  `docs/rules/process/one-screen-per-unchained-pool.md`,
  whose russ quote names Cloudflare).

`daily` is not in `admission.PACED_LINE_KINDS`, so no pace line applies.

### 2. "OpenCode Go" and "OpenCode Go month"

This is not a gap. The pool reads its window from the Go console by
`window = "month"` (`dashboard.go_reading`), and the dashboard records those
readings under the pool's own name, the name admission reads.
`pools_history.json` holds 3802 rows of it, the last read at 12:43Z:

```capture=docs/plan/notes/f1155-quota-list/captures/history-pools.log
OpenCode Go                   3802 rows, last 2026-11-20T12:43:56Z 100.0% resets 2026-11-24T07:20:38Z
```

`dashboard.pool_reading` names the row such a pool stands for,
`"OpenCode Go " + opencode_go.WINDOW_LABELS[window]`, which is what
`dashboard_lanes.parse_go_usage` writes. The check counts the month row as
judged. `test_the_go_month_pool_is_judged_by_the_go_month_reading` pins this.
Neither the code nor the tracked config needs a rename. Renaming the pool would
orphan its history and the local file's name.

### 3. Pools with no reading

- **Claude session.** A meter exists, and it is wired twice:
  - the usage panel's "Current session" line
    (`dashboard_lanes.parse_claude_usage`);
  - the `five_hour` window of Claude Code's `rate_limit_event`
    (`dashboard.RATE_LIMIT_POOLS`).

  Claude Code stopped reporting the window. F966 measured no
  `five_hour` event after 2026-11-01T01:08:22Z. The pool's last history
  row, in the block after this list, still names a window that reset on
  2026-11-01: the stale window F966 fixed.
  There is nothing to wire. If the window returns, the parsers read it again.
  The seed pool has a `no_reading` that says so, and the local edits give
  the local pool one. Each refresh would otherwise name the pool, since its
  row is not among the rows `quota.json` holds ("The check and its tests").
- **OpenCode free tier.** No meter exists. OpenCode's Zen docs
  (opencode.ai/docs/zen/, "Free models", read 2026-11-20) give no endpoint,
  command or panel that reads free-model use. The only listing endpoint,
  `GET https://opencode.ai/inference/v1/models`, returns model metadata, and
  the only numeric cap is per model ("LongCat 2.5 Free ... a limit of 100
  requests per day"). foreman's mark in `model_availability.json` remains
  the signal. `no_reading` says so in the seed.
- **DeepSeek credit.** A meter exists and is wired: `GET /user/balance`
  (api-docs.deepseek.com/api/get-user-balance, cited in
  `openrouter_meter.read_deepseek_status`). `dashboard.deepseek_reading` shows
  the balance after a `refresh --read-meters`, or from the newest
  `deepseek.json` of a DeepSeek foreman run. Otherwise the row says "no
  reading" (tools/agents/README.md, "DeepSeek credit"). As a `credit` it is
  not in quota.json, and admission does not pace it, so the check counts its
  own meter as its reading.
- **Yubaba.** No meter exists, and none can: Yubaba is a local server
  (`yubaba = "local"` in `model_chains.toml` `[providers]`) with no allowance.
  The Servers panel shows whether it is busy (`dashboard.py`, `servers`).
  Its local pool needs a `no_reading`.

The Claude session's last history row:

```capture=docs/plan/notes/f1155-quota-list/captures/history-pools.log
Claude session                 250 rows, last 2026-11-15T23:53:27Z 27% resets 2026-11-01T02:00:00Z
```

### 4. The five-hour windows

The weekly line is the binding constraint, and a five-hour allowance would
only move weekly spend earlier. Admission puts no ceiling or line on a
five-hour pool:

- `session` is in neither `admission.PACED_KINDS` (`budget_refusal`) nor
  `admission.PACED_LINE_KINDS` (`pace_refusal`).
- `admission.KIND_WINDOWS` gives a session window only its length.

So nothing in admission holds work back because of a five-hour window. What
holds it is the weekly pace line (`admission.pace_line`: the target times the
share of the week gone), with `pace_week_pools = true` in
`config/admission.toml`. On the 12:38Z readings, three weeks are at or over
their line, and only ChatGPT Plus (0.6 points) and MiniMax have room
(Go's week has room, but its month is 100% used):

```capture=docs/plan/notes/f1155-quota-list/captures/five-hour.log
Claude week            used   4.0  resets 2026-11-27T08:00:00Z  163.4 h left  line   2.6  room   -1.4
Gemini week            used  34.0  resets 2026-11-25T02:50:49Z  110.2 h left  line  32.7  room   -1.3
agy Claude/GPT week    used  46.0  resets 2026-11-26T05:31:13Z  136.9 h left  line  17.6  room  -28.4
ChatGPT Plus week      used  23.0  resets 2026-11-25T18:55:59Z  126.3 h left  line  23.6  room   +0.6
MiniMax week           used  17.0  resets 2026-11-25T18:42:51Z  126.1 h left  line  23.7  room   +6.7
OpenCode Go week       used   0.0  resets 2026-11-23T00:00:00Z   59.4 h left  line  61.4  room  +61.4
```

Every five-hour window draws on its week, but no provider publishes how much
of a week a full five-hour window is, and no meter reports it. The figures
below are an estimate, not a known weighting. The script below pairs each
history reading of a week with the reading of its five-hour window taken at
the same moment, and divides the rises of both, skipping any pair across a
reset of either window:

```python
"""F1155 finding 4: weekly lines from quota.json, and the week points one
five-hour window's 100% holds, from pools_history.json deltas."""
import collections
import json
import sys

sys.path.insert(0, "tools/agents")
import admission

# The capture's body, after its header's "---" line, is quota.json.
with open(sys.argv[1], encoding="utf-8") as f:
    quota = json.loads(f.read().split("\n---\n", 1)[1])
with open(sys.argv[2], encoding="utf-8") as f:
    history = json.load(f)
now = admission.parse_time(sys.argv[3])
print("now", now.isoformat())
weeks = {row["pool"]: row for row in quota}
for name in ("Claude week", "Gemini week", "agy Claude/GPT week",
             "ChatGPT Plus week", "MiniMax week", "OpenCode Go week"):
    row = weeks[name]
    pool = {"kind": "weekly", "target": 95}
    resets = admission.parse_time(row["resets"])
    hours_left = (resets - now).total_seconds() / 3600
    line = admission.pace_line(pool, row["resets"], now)
    print("%-22s used %5.1f  resets %s  %5.1f h left  line %5.1f  room %+6.1f"
          % (name, row["used_pct"], row["resets"], hours_left, line,
             line - row["used_pct"]))
pairs = {"Gemini week": "Gemini five-hour",
         "agy Claude/GPT week": "agy Claude/GPT five-hour",
         "ChatGPT Plus week": "ChatGPT Plus five-hour",
         "MiniMax week": "MiniMax five-hour"}
readings = collections.defaultdict(dict)
for row in history:
    readings[row["pool"]][row["when"]] = row
for week, five in pairs.items():
    times = sorted(set(readings[week]) & set(readings[five]))
    week_total = five_hour_total = 0.0
    for before, after in zip(times, times[1:]):
        week_before, week_after = readings[week][before], readings[week][after]
        five_before, five_after = readings[five][before], readings[five][after]
        if (week_before["resets"] != week_after["resets"]
                or five_before["resets"] != five_after["resets"]):
            continue
        week_rise = week_after["used_pct"] - week_before["used_pct"]
        five_hour_rise = five_after["used_pct"] - five_before["used_pct"]
        if week_rise >= 0 and five_hour_rise >= 0:
            week_total += week_rise
            five_hour_total += five_hour_rise
    ratio = week_total / five_hour_total if five_hour_total else float("nan")
    print("%-22s %4d paired readings: week +%.1f over five-hour +%.1f: a "
          "full five-hour window = %.1f week points"
          % (week, len(times), week_total, five_hour_total, ratio * 100))
```

It was run from the lane's root as this block, taken from the note
(`captures/five-hour.log`'s header), on the committed
`captures/quota-json.log` and the live `pools_history.json`. That history is
a rolling week that the meters add to every few minutes, so the run read it
as it stood at 15:29Z: its pair counts and ratios include readings after
12:38Z and are not the 12:38Z figures.

```capture=docs/plan/notes/f1155-quota-list/captures/five-hour.log
Gemini week             874 paired readings: week +161.0 over five-hour +553.0: a full five-hour window = 29.1 week points
agy Claude/GPT week     874 paired readings: week +92.0 over five-hour +179.0: a full five-hour window = 51.4 week points
ChatGPT Plus week       698 paired readings: week +77.0 over five-hour +492.0: a full five-hour window = 15.7 week points
MiniMax week            697 paired readings: week +63.0 over five-hour +640.0: a full five-hour window = 9.8 week points
```

The conclusion does not rest on these estimates. A week has 168 / 5 = 33.6
five-hour windows, and 22 to 27 are left in each of these weeks. Use that goes
unused in one window stays in the week, so the five-hour share is not a
separate allowance that expires. Taken as estimates, the figures say how many
full windows would take each week from its use to 95%: about 1 for agy
((95 - 46) / 51.4), 2.1 for Gemini, 4.6 for ChatGPT Plus and 8 for MiniMax
((95 - 17) / 9.8). agy's week could be used up in about one five-hour window.
The proposal below rests on the weekly line, not on these figures: any
allowance beyond the weekly line moves the week's spend earlier,
which is exactly what the pace line forbids
(`docs/rules/process/pace-week-pools-until-planning.md`).

**Proposal:** do not build a five-hour allowance. If the held work
matters more than an even pace, change the weekly line itself:
`pace_week_pools`, the ramp or the targets. A five-hour exemption would not
help. This note proposes no `cap_5h` values: the providers publish no
week-to-five-hour weighting, and the ratios above are estimates. Admission
does not change, so no `formal/` model changes.

## The check and its tests

`dashboard.quota_gaps(pools, readings)` takes the reading names given and
lists three kinds of gap:

- each reading that no pool is judged by;
- each pool of a usage meter (`dashboard.USAGE_METERS`) whose reading is not
  among them, unless it sets a `no_reading`;
- each pool no meter reads that sets no `no_reading`.

A credit is read by its own meter and an OpenCode Go window from the console,
so neither needs a `quota.json` row. `no_reading` is the new pool key, the
reason in words: `load_pools` refuses one that is not a non-empty string.
`tools/agents/config/pools.toml` documents it, and
`testdata/pools.example.toml` shows it.

It runs in two places, and proves a different thing in each:

- In `//tools/agents:dashboard_test`, on the tracked seed against every name
  a meter can write (`dashboard_lanes.POOL_ORDER`). This proves the seed's
  names: every row has a pool, and every pool a row name or a reason.
- In every `dashboard.py refresh` (`dashboard.collect_pools`), on the pools
  file in use against the rows `quota.json` holds, once that file exists.
  Each gap becomes one `pools:` error on the dashboard. This is the only
  place a meter that has stopped writing a pool's row (the Claude session)
  is named, and the only check of the local file. No test sees the live rows
  or the local file. No new tool was added.

| Test (`tools/agents/dashboard_test.py`) | Pins |
|---|---|
| `QuotaListTest.test_the_seed_pools_and_the_quota_readings_match` | the seed has no gap (findings 1 and 3 in the seed) |
| `QuotaListTest.test_the_seed_says_why_the_claude_session_has_no_row` | the seed's Claude session has a `no_reading` (finding 3) |
| `QuotaListTest.test_a_reading_with_no_pool_is_named` | finding 1 |
| `QuotaListTest.test_the_go_month_pool_is_judged_by_the_go_month_reading` | finding 2 |
| `QuotaListTest.test_a_pool_no_meter_reads_says_why` | finding 3 (free tier, Yubaba) |
| `QuotaListTest.test_a_credit_is_read_by_its_own_meter` | finding 3 (DeepSeek) |
| `QuotaListTest.test_a_pool_judged_by_a_reading_no_meter_writes_is_named` | a reading no meter writes; [F1158](f1158-argon-pool.md) deletes the seed's Argon pool and handling |
| `QuotaListTest.test_the_workers_ai_target_is_foremans_ceiling` | the seed's Workers AI target stays `foreman.CLOUDFLARE_CEILING_PCT` |
| `QuotaListRefreshTest.test_a_reading_with_no_pool_is_an_error_of_the_refresh` | the local file's drift is reported |
| `QuotaListRefreshTest.test_a_cloudflare_pool_reads_the_workers_ai_day` | the `cloudflare` meter and the daily window |
| `QuotaListRefreshTest.test_a_pool_whose_reading_quota_json_lacks_is_an_error` | a pool whose row the meters stopped writing is named by the refresh |
| `QuotaListRefreshTest.test_a_quota_row_that_is_not_an_object_is_skipped` | a `quota.json` row that is not an object is no reading: the check and `meter_candidates` skip it, with a usage-meter pool configured (otherwise `newest_reading` raises on it and the pools section goes stale) |
| `QuotaListRefreshTest.test_a_quota_row_with_no_pool_name_is_skipped` | a `quota.json` row that names no pool reports no gap |
| `QuotaCommandTest.test_a_kept_row_that_is_not_an_object_is_cleared` (`dashboard_lanes_test`) | the quota run drops a `quota.json` row that is not an object and keeps the rows it can read |
| `JudgePoolTest.test_a_metered_daily_pool_without_a_reading_says_so` | a Workers AI day nothing read shows "no reading", not "unused" |
| `JudgePoolTest.test_a_marked_metered_daily_pool_is_paused` | a marked Workers AI day shows "paused", as any metered pool does |
| `LoadPoolsTest.test_no_reading_is_a_reason_in_words` | `no_reading` is a non-empty string |

The tests went in first, in their own commit, and fail on the tree before
the fix (`captures/red.log`, the tests-only commit's tree). In
`dashboard_test` the Workers AI pool does not load (the seed has no such pool
and no meter could read it), `quota_gaps` does not exist, the daily pool is
judged by its mark only, and `no_reading` is not checked:

```capture=docs/plan/notes/f1155-quota-list/captures/red.log
KeyError: 'Cloudflare Workers AI daily'
```

```capture=docs/plan/notes/f1155-quota-list/captures/red.log
AttributeError: module 'dashboard' has no attribute 'quota_gaps'. Did you mean: 'quota_share'?
```

```capture=docs/plan/notes/f1155-quota-list/captures/red.log
AssertionError: Tuples differ: ('spent', 'out of neurons, until cleared') != ('paused', 'out of neurons, until cleared')
```

```capture=docs/plan/notes/f1155-quota-list/captures/red.log
AssertionError: 'unused' != 'no reading'
```

```capture=docs/plan/notes/f1155-quota-list/captures/red.log
AssertionError: ValueError not raised
```

```capture=docs/plan/notes/f1155-quota-list/captures/red.log
AssertionError: Lists differ: [] != ["pools: the pool 'Claude session' is judg[54 chars]tes"]
```

```capture=docs/plan/notes/f1155-quota-list/captures/red.log
AssertionError: Lists differ: [] != [95.0]
```

```capture=docs/plan/notes/f1155-quota-list/captures/red.log
FAILED (failures=7, errors=8)
```

In `dashboard_lanes_test` the quota run keeps a row that is not an object:

```capture=docs/plan/notes/f1155-quota-list/captures/red.log
AssertionError: False is not true : [1, {'pool': 'Claude week', 'used_pct': 57, 'resets': '2026-10-23T08:00:00Z'}]
```

```capture=docs/plan/notes/f1155-quota-list/captures/red.log
FAILED (failures=1)
```

On the fix's tree the touched targets, and the tests that read the seed, pass,
run with `--nocache_test_results` (`captures/green.log`):

```capture=docs/plan/notes/f1155-quota-list/captures/green.log
//tools/agents:admission_test                                            PASSED in 3.3s
//tools/agents:cold_boot_test                                            PASSED in 4.2s
//tools/agents:dashboard_lanes_test                                      PASSED in 13.0s
//tools/agents:dashboard_test                                            PASSED in 5.4s
//tools/agents:deferred_launch_test                                      PASSED in 1.9s
//tools/agents:model_chain_test                                          PASSED in 2.3s
```

The Workers AI target is a copy of `foreman.CLOUDFLARE_CEILING_PCT`, held to
it by `test_the_workers_ai_target_is_foremans_ceiling`. With the seed's
`target` set to 94 for one run, that test fails (`captures/drift-red.log`):

```capture=docs/plan/notes/f1155-quota-list/captures/drift-red.log
AssertionError: Lists differ: [94] != [95.0]
```

## Edits to the local pools file

The seed's new pools say `plan = "set in ~/.config/dcfs/pools.toml"`, as every
other seed pool does: the seed's convention for a plan only the local file
names.

All of these go in `~/.config/dcfs/pools.toml`. This lane cannot read that
file, so each edit is stated as a key to add to the pool of that name, or as a
whole table to add.

1. Add the Workers AI pool (finding 1):

   ```toml
   [[pool]]
   name = "Cloudflare Workers AI daily"
   plan = "Workers AI free allocation, 10,000 neurons a day"
   plan_usd = 0
   kind = "daily"
   meter = "cloudflare"
   reading = "Cloudflare Workers AI daily"
   target = 95
   providers = ["cloudflare-workers-ai"]
   ```

   Without `providers`, the dashboard shows the day, but admission still does
   not account for it. With it, admission holds Knuth's Workers AI screens at
   95% of the day and to one at a time (finding 1). The `cloudflare` meter
   exists only once this branch lands: before that, `load_pools` refuses the
   table and the pools section goes stale.
2. Claude session: add

   ```toml
   no_reading = """\
     Claude Code reports no five-hour window since 2026-11-01 \
     (F966)"""
   ```

   The other option is to delete the pool. Its `providers = []` already keeps
   jobs off it.
3. OpenCode free tier: add

   ```toml
   no_reading = """\
     OpenCode's Zen docs name no usage reading for the free models \
     (opencode.ai/docs/zen/, "Free models"); foreman marks the provider \
     when a job meets the cap (model_availability.json)"""
   ```

4. Yubaba: add

   ```toml
   no_reading = """\
     a local server with no allowance; the Servers panel shows whether it \
     is busy"""
   ```

5. Gemini 4 Argon week: delete the pool, as
   [F1158](f1158-argon-pool.md) deletes the seed pool and Argon handling.
6. DeepSeek credit, OpenCode Go and the ChatGPT Plus pools: no edit.

After the refresh that follows these edits, the dashboard's errors should
show no `pools: the reading ...` or `pools: the pool ...` lines. Any that
remain name a pool this list missed.
