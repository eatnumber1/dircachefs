# F971: quota planning

Main 453 and 459 set F971: admission counts blocked preferred work as
known future demand on a pool, so it plans each perishable pool's spend
to its reset instead of letting other work drain it first. The evidence
(Main 458): the Gemini week went from 66% to 88% in 47 minutes on
2026-11-15 with six days to its reset, while Carbon, which draws on that
pool, was unavailable most of the week. Main 513 and 514 added two
things: an idle-pool event (russ's gap at 15:4x PST) and wakes by plan.
russ corrected the second (2026-11-15 ~17:40 PST, relayed in Main 516):
"My 'wake at planned times' is not a rule, and you shouldn't take it
as such. As stated it has issues (spend can overrun if some work is
slower than planned and others wake). I'm just saying that with quota
planning there needs to be a way that agents wake according to plan plus
reality."

## Rulings (Main 514)

- Blocked work counts as demand from its blocking mark's `until`, when
  its measured service fits between then and the pool's reset. A mark
  until cleared, or a cost not measured, reserves nothing: holding room
  for work that may never run would waste the pool (P1).
- "Could run on it" includes screens, whose entries are on no chain: any
  deferred record, waiting turn or held screen whose entry draws the
  idle pool. The case: Yubaba sat idle after F979 landed while Knuth's
  qwen3.8-27b screen, refused earlier on "no quota window for Yubaba",
  could run there; Cloudflare sat idle after its 16:00 renewal with
  gemma-4-26b waiting. Nobody restarted either until Main asked.
- The idle event goes to the owner of the work that could run there
  (its launcher or the record's notify); to Main only when no owner is
  known.
- The one-screen limit stays: it is russ's own screen rule, not pacing.
- Pacing was disabled, not deleted (russ, Main 503), and russ turned it
  back on 2026-11-16 and 2026-11-17; what F985 does on
  `date:2026-12-15` (russ, Main 516: "Dec 15th sounds good") is in
  `docs/rules/process/pace-week-pools-until-planning.md`.

## Model

`formal/admission_quota_planning.tla`: one perishable pool that resets at
`Horizon`; a preferred job B, blocked until `BUntil` (or until cleared);
lower-priority jobs that are ready; an idle pool a screen waits for. A
free pool (a zero window: Yubaba, NVIDIA, Cloudflare) qualifies from
`FreeAt`, its renewal or a landing; a perishable one (MiniMax's five-hour
and week windows, Main 515: a paid subscription, not a free pool) only
from `RampFrom`, its last ramp before its reset. One `Tick` is one
deferred sweep.

| Property | Says |
|---|---|
| `PreferredFunded` | blocked work whose block ends in time still fits |
| `Conserves` | no fitting job is refused for room nothing can use |
| `NotBeforePlan` | a coordinator is not woken before its plan |
| `PlannedWorkWoken` | a coordinator with planned work is woken |
| `SlotSafe` | woken work does not run beside slower-than-planned work |
| `IdleReported` | an idle free pool's waiting work is told and runs |
| `OnePerEpisode` | one tell per idle episode |
| `NoFalseIdle` | a perishable pool is told idle only in its ramp |

The cells (`MC_admission_quota_planning*.cfg`): B blocked until 2, its
mark until cleared, its mark ending too late for its service, a
perishable idle pool, and the job on B's pool running a sweep past its
plan (`_slow`). The
broken versions under `known_bugs/`, each failing its property
(`captures/model-known-bugs.log`):

| Version | Fails |
|---|---|
| `none`: admission before F971, nothing held | `PreferredFunded` |
| `hoard`: held while the mark lasts until cleared | `Conserves` |
| `early`: woken when queued, before its start | `NotBeforePlan` |
| `blind`: launched on the wake, no fresh decision | `SlotSafe` |
| `silent`: no idle-pool event | `IdleReported` (temporal) |
| `paid_as_free`: a perishable pool taken for free | `NoFalseIdle` |

The cells pass (`captures/model-cells.log`). The perishable cell and
`paid_as_free` came with Main 515 (`captures/model-perishable.log`);
`_slow`, `blind` and `early`'s new property with Main 516
(`captures/model-wakes.log`).

A wake comes from the plan, not a timer, and is not a launch: the deferred
sweep (the refresh unit's ExecStartPost, which already runs) wakes a
coordinator no earlier than its planned start, and the woken work then
asks admission afresh, against the current readings and the work still
running. So a job that runs slower than planned holds its slot and its
spend, and the woken work waits for it instead of overrunning (russ,
Main 516). F971 models this; F986 designs and builds the wakes after F971
lands (Main 514's leave: too big for one land with planning, the idle
event and the pacing switch).

## The idle-pool event and held screens (Main 519)

A held screen is a deferred launch (Main 519: "One queue, not two"):
screen_driver already deferred a held unit through `deferred_launch.defer`
with its entry and Knuth's notify command; it now records the hold's end as
`not_before`. Its pools are `record_buckets`', read from its entry, so they
are not stored twice. The deferred sweep tells of idle pools before it tries
the records (`deferred_launch.idle_pools`; captures `held-*.log`,
`idle-*.log`). A pool is busy while the foreman jobs that draw it fill
its `concurrency` (read from `/proc`, as `screen_refusal` reads screens:
admission charges a zero window nothing) or a reservation charged to it
is open; a free pool's episode ends when a sweep sees fewer jobs on it
than the sweep before, even with one still running (Hamming's Opus seat
f971d; a job that starts and ends between two sweeps, or ends as another
starts, is not seen; captures `count-*.log`).
Main ruled on the two gaps Hamming's Opus seat f971a raised in Main 526,
answering Erlang's report after message 521 (Main asked that the ruling be
cited as Main 521; the one-screen limit's chained-pool scope, asked in the
same report, is still open). A waiting turn is not told of (Main 514 named
it; Erlang's proposal stands: its coordinator could not run it, and the
session sweep asks admission again after each refresh). The line for a
record with no owner goes to the sweep's stderr only until F972 lands, and
then to Main's inbox (F972's done condition says so).

## Queued after F971 and F972

Main 518, low priority, to fold into F869 (mark-metered pools; no row
file on main yet): NVIDIA's free API documents rate limits, not
concurrency (https://build.nvidia.com/faq, read by Knuth 2026-11-15: "Up
to 40 rpm", "10,000 requests per day", "Rate limits may vary by model and
traffic from other users may cause throttling"). Admission gives NVIDIA a
pool for every job, with a daily request allowance of 10,000 and a rate
bound of 40 rpm and no concurrency cap. Knuth's F987 drops screen_driver's
unsourced one-job busy guard.

Main 532, low priority, also for F869's meter work, after F972 and F986:
Cloudflare Workers AI's free allocation behaves like a rolling 24-hour
window, not the documented reset. The pricing page
(developers.cloudflare.com/workers-ai/platform/pricing/) says "All limits
reset daily at 00:00 UTC". Knuth's evidence: the day was burned on
2026-11-15 between about 07:45Z and 08:20Z. The provider then refused
gemma-4-26b on 2026-11-16 at 00:09Z, 00:27Z and 01:52Z ("you have used up
your daily free allocation of 10,000 neurons") while our GraphQL meter read
0%. A one-request probe answered at 08:59Z, about 24 hours after the burn.
That is consistent with a rolling window but does not prove one, and
neither admission's fixed-reset window nor the meter's UTC day matches it.
F869 models the pool as a rolling 24-hour window: the sum of the GraphQL
per-request history over the last 24 hours, not the UTC day. If it does not,
it says why.
