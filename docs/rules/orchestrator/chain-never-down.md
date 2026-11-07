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
index_order: 705
index_text: Model chains: fall back to the same tier or higher, never silently down. The orchestrator's proposal, 2026-10-21, which russ accepted when he asked for the tool ("with fallback logic in case we run out of credits?").
---

Fall back to the same tier or a higher one, never silently down: `pick`
says on stderr which entries it skipped and why.

A provider going offline (marked exhausted, or russ taking a machine down)
moves its work to the chain's next entry; it never stops the work
(russ, 2026-10-23, after Yubaba's jobs were killed instead: "If I decide
to take Yubaba offline, you should fall back.").
