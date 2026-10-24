---
id: rule-route-before-dispatch
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: route-before-dispatch
order: 10
layout: block
title: Route before dispatch
index: process
index_order: 580
index_text: Gemini and agy: route each dispatch, run jobs through foreman (direct agy only for usage reads), size jobs to the pool, write jobs obey the same rules.
---

9. Route before each dispatch (russ, 2026-10-17: "Also are you remembering
   to use Gemini when appropriate?", and 2026-10-18: "remember to use
   Gemini and 'agy Claude/GPT' too."). Ask "could Gemini Flash do this?" and
   consider the four routes: a Claude Code subagent, agy Gemini, agy Claude
   (`claude-opus-5-5-*`, `claude-sonnet-5-5-*`) and agy GPT-OSS. Read-only
   research, source greps, doc accuracy passes and self-contained tests go to
   Gemini, within its daily share of the remaining weekly pool; Claude keeps
   protocol and model work, reviews (Flash reviews proved too lenient) and
   judgement-heavy design. A job that needs Claude-grade judgement but not
   the session's tools can run through agy instead of a Claude Code subagent.
