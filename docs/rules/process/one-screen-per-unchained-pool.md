---
id: rule-one-screen-per-unchained-pool
kind: local
mechanized: //tools/agents:admission_test
audience: [orchestrator]
strength: rule
section: pace-claude-quota
order: 30
layout: bullet
title: One screen at a time on a pool no chain draws
index: process
index_order: 646
index_text: On a pool no model_chains entry draws, Knuth's screens run one at a time, with or without pacing (Main 514's ruling; russ, 2026-11-15: "Knuth should probably do one screen at a time per pool or he'll burn through all the quota before any model passes").
---

**One screen at a time on a pool no chain draws** (russ, 2026-11-15,
relayed by Main in Main 466 to Erlang, verbatim: "Knuth should probably do
one screen at a time per pool or he'll burn through all the quota before
any model passes"). Main's ruling (Main 514), not russ's words: it is a
screen rule of its own, not part of pacing, so it holds whether pacing is
on or off. Main's reading (Main 466 to Erlang): on a pool no chain draws,
screens are unpaced but run one at a time per pool. On a pool a chain
draws, pacing, while it is on (`pace_week_pools`), holds screens back;
with it off, quota planning (F971) is what protects that pool's chain work
(Erlang's reading, asked of Main in Erlang's report after Main 521; if
Main does not confirm it, the limit applies to every pool, as russ's "per
pool" says, and `screen_refusal` widens with it).
Admission (`screen_refusal`) sees the screens that run: the foremen
`screen_driver.py` starts with `--parent F158`, read from `/proc`
(`check --running-from-proc`). It is not told whether the job it judges is a
screen, so on such a pool it refuses any job while a screen runs there; the
only jobs there are screens (russ, 2026-11-15, relayed by Main in Main 463
to Erlang: "for a pool like Minimax and Cloudflare which is entirely
unused otherwise, he's the pacing rule should be that he is free to spend
without limit until a model becomes part of a chain"; Main's reading: a
pool no `model_chains.toml` entry draws, deciding or not).
Whether a chain draws a pool is `chained_pools`, read by `check` from the
chain file each time (`--chains`, else as `model_chain.py`); a chain file
it cannot read exempts nothing. The refusal is one of capacity (exit 1),
so foreman defers the launch.
