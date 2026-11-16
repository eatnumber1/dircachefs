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
index_text: On a pool no model_chains entry draws, Knuth's screens run one at a time, with or without pacing (russ, 2026-11-15: "Knuth should probably do one screen at a time per pool or he'll burn through all the quota before any model passes").
---

**One screen at a time on a pool no chain draws** (russ, 2026-11-15,
relayed by Main in Main 466 to Erlang, verbatim: "Knuth should probably do
one screen at a time per pool or he'll burn through all the quota before
any model passes"). It is russ's own screen rule, not pacing, and stays
while pacing is off (Main 514). Main's reading (Main 466 to Erlang): on a
pool no chain draws, screens are unpaced but run one at a time per pool.
Admission (`screen_refusal`) sees the screens that run: the foremen
`screen_driver.py` starts with `--parent F158`, read from `/proc`
(`check --running-from-proc`). It is not told whether the job it judges is a
screen, so on such a pool it refuses any job while a screen runs there; the
only jobs there are screens (the reading of russ's "entirely unused
otherwise" in
[pacing's rule](/docs/rules/process/pace-week-pools-until-planning.md)).
Whether a chain draws a pool is `chained_pools`, read by `check` from the
chain file each time (`--chains`, else as `model_chain.py`); a chain file
it cannot read exempts nothing. The refusal is one of capacity (exit 1),
so foreman defers the launch.
