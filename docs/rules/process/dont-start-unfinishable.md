---
id: rule-dont-start-unfinishable
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: dont-start-unfinishable
order: 10
layout: block
title: Dont start unfinishable
index: process
index_order: 600
index_with: route-before-dispatch
---

11. Don't start work you can't finish (russ, 2026-10-18, offering the last of
   the week's Gemini quota): size a job to the remaining pool. With a few
   points left, pick a small bounded job (a short review), not a large one
   that could die midway. agy Opus at high effort drains its pool in minutes:
   check headroom before each such job and give it work that is safe to
   abandon.
