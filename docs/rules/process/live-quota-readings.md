---
id: rule-live-quota-readings
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: live-quota-readings
order: 10
layout: bullet
title: Live quota readings
index: process
index_order: 630
index_text: Quota: read the pools live, spend each pool along its line with nothing reserved, held or exempt, move read-only jobs off the Claude plan (russ, 2026-10-18; 2026-11-14; 2026-11-29).
---

**Readings.** Claude: `python3 -I tools/agents/claude_usage.py`
(the session and weekly panels of `/usage`, through a pseudo-terminal;
approximate: local sessions only). Gemini, and the Claude/GPT pool inside
Antigravity: `agy -p "/usage"`. Read both before each dispatch; log a
snapshot when a day starts. Read the pools live, never from the hourly
dashboard reading alone (russ, 2026-10-18: "Why do we keep relying on
stale hourly readings?"): the two commands above are the live read; a
decision never rests on the hourly reading alone. `dashboard_lanes.py quota`
is only what the hourly hook records for the dashboard
(`quota.json`, `budget.json`). A live read is event-driven, not a timer.
An outer deadline includes lock queue time and may abort a healthy queued
Claude reader; the meter's own panel deadline starts after lock acquisition.
