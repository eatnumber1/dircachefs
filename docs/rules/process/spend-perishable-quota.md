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
orchestrator, when we're getting off track."). The foreman that owns model
selection and chains:

1. tracks every perishable pool (Claude Max week and session, Gemini week and
   five-hour, agy Claude/GPT week and five-hour, Gemini 4 Argon week, the
   ChatGPT Plus and OpenCode Go windows, the free daily caps) as used
   percent, elapsed percent of its window and projected percent at reset,
   against spending it by its reset without running out early (the Claude
   Max week targets 95%);
2. when a pool drifts off plan in either direction (running out early, or
   heading to expire unspent), messages every foreman with the routing change
   that fixes it and the orchestrator with one line per pool;
3. does not wait to be asked: it checks at least as often as the
   orchestrator's heartbeats.
