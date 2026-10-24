---
id: rule-chain-never-down
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: chain-never-down
order: 10
layout: bullet
title: Chain never down
index: process
index_order: 700
index_text: Model chains: fall back to the same tier or higher, never silently down. The orchestrator's proposal, 2026-10-21, which russ accepted when he asked for the tool ("with fallback logic in case we run out of credits?").
---

Fall back to the same tier or a higher one, never silently down: `pick`
says on stderr which entries it skipped and why.
