---
id: rule-spend-perishable-quota
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: model-choice
order: 30
layout: bullet
title: Spend perishable quota
index: process
index_order: 697
index_text: Spend every kind of perishable quota before it expires; the routing foreman tracks each pool's pacing and prompts every foreman and the orchestrator when one drifts (russ, 2026-11-01: "set us up to spend every kind of perishable quota before it expires"; "make sure that the foreman who manages routing is aware that it needs to keep track of this, and prompt all the other foreman, and you the orchestrator, when we're getting off track.").
---

**Spend every perishable quota before it expires** (russ, 2026-11-01: "set
us up to spend every kind of perishable quota before it expires"; "Please
make sure that the foreman who manages routing is aware that it needs to
keep track of this, and prompt all the other foreman, and you the
orchestrator, when we're getting off track."). It refines
[non-perishable credits](/docs/rules/process/non-perishable-credits.md): the
orchestrator still decides the balance, and the foreman that owns model
selection and chains watches the pools and prompts. The routing foreman's
reading of russ's words:

1. it tracks every perishable pool in `~/.config/dcfs/pools.toml` (the
   Claude Max week and session, the Gemini, agy Claude/GPT and Gemini 4
   Argon windows, the ChatGPT Plus and OpenCode Go windows and the free
   daily caps are the pools of 2026-11-01) as used percent, elapsed
   percent of its window and projected percent at reset, against spending
   it by its reset without running out early (the Claude Max week's target
   is in [pace Claude quota](/docs/rules/process/pace-claude-quota.md));
2. when a pool drifts off plan in either direction (running out early, or
   heading to expire unspent), it messages every foreman with the routing
   change that fixes it and the orchestrator with one line per pool;
3. it does not wait to be asked: it checks at every heartbeat of the
   orchestrator (its periodic wake-up) and after any run that fails on a
   quota.
