# F1019: Argon draws the Gemini Models pools

Main 546 (2026-11-16): agy's usage panel lists Gemini Models as Carbon,
Argon, Hydrogen, both Orchestrators and Flash, with no Gemini 4 Argon group
(Knuth read it that day). F536 (2026-11-05) is the first record of the
change: a /usage with no Argon row, and Argon drawing the Gemini five-hour
window. Until then agy billed Argon in its own week. Three places still
charged today's Argon use to a "Gemini 4 Argon week" with no meter:

- `quota_share.pool_of` sent every agy Argon row to `ARGON_WEEK`. It now
  goes by the row's `dispatched` day: before `ARGON_IN_GEMINI_SINCE`
  (2026-11-05) the Argon week, on or after it, or with no day, the Gemini
  week, as Flash and Hydrogen. `cost_data.pool_label` takes a job's day and
  `row_job` and the run-session jobs pass the ledger row's, and
  `pool_draws.run_draws` a run's start, so October's Argon tokens stay in
  October's Argon weeks. Admission's pools already
  route `agy/gemini` entries, Argon among them, to the Gemini week and
  five-hour pools.
- `dashboard_lanes`'s `quota` command read a "Gemini 4 Argon" line of the
  live panel as that week. It now drops it, so `quota` writes no Argon row
  and F966's vanished-window rule (`AGY_WINDOWS`) drops a kept one at the
  next read. `agy_pool` still reads the line, so a saved panel from before
  the change (`dashboard.parse_panels`) keeps its Argon week.
- `dashboard_lanes.POOL_ORDER` listed the Argon week, so `quota_reading`
  printed "Gemini 4 Argon week: unreadable" and called a reading of today's
  panel incomplete. The week is no longer listed.

Superseded by [F1158](f1158-argon-pool.md): the seed pool, report column
and all Argon-specific row handling, including historical handling, are
deleted. The following describes the earlier implementation only.

Left as they were: `quota_share.POOLS` kept the Argon week, whose column in
the harness report and the cost charts holds the Argon rows from before
2026-11-05; `foreman.agy_pool_group` still checks an Argon row if /usage
ever prints one again (F536); `config/pools.toml` still has the Argon pool,
which no route reaches and F966 leaves out once its window ends.

Captures: `argon-gemini-pool/captures/red.log` and `green.log` (the first
round), `r1-red.log` and `r1-green.log` (the day of an Argon row, Hamming
r1), `r2-red.log` and `r2-green.log` (the start of a run, Hamming r2).
