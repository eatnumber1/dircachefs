# F1019: Argon draws the Gemini Models pools

Main 546 (2026-11-16): agy's usage panel lists Gemini Models as Carbon,
Argon, Hydrogen, both Orchestrators and Flash, with no Gemini 4 Argon group
(Knuth read it that day). Two places still charged Argon to a "Gemini 4
Argon week" with no meter:

- `quota_share.pool_of` sent an agy Argon row to `ARGON_WEEK`. It now falls
  through to the Gemini week, as Flash and Hydrogen do. Admission's pools
  already route `agy/gemini` entries, Argon among them, to the Gemini week
  and five-hour pools.
- `dashboard_lanes.agy_pool` read a "Gemini 4 Argon" panel line as that
  week. It now reads it as no pool, so `quota` writes no Argon row, and
  F966's vanished-window rule (`AGY_WINDOWS`) drops a kept Argon row at the
  next read.
- `dashboard_lanes.POOL_ORDER` listed the Argon week, so `quota_reading`
  printed "Gemini 4 Argon week: unreadable" and called a reading of today's
  panel incomplete. The week is no longer listed.

The harness report's per-step shares change with it: in its fixture,
Argon's 500,000 tokens now share the Gemini week's reading.

Left as they are: `quota_share.POOLS` still lists the Argon week, so the
harness report and the cost charts keep an Argon column that stays empty;
`foreman.agy_pool_group` still checks an Argon row if /usage ever prints
one again (F536); `config/pools.toml` still has the Argon pool, which no
route reaches and F966 leaves out once its window ends.

Captures: `argon-gemini-pool/captures/red.log` (the tests on the code
before), `argon-gemini-pool/captures/green.log` (after).
