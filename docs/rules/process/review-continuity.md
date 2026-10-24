---
id: rule-review-continuity
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: review-continuity
order: 10
layout: block
title: Review continuity
index: process
index_order: 120
index_text: One reviewer per step: the same reviewer for a step's slice reviews and fix re-reviews, a fresh one for the last whole-branch check (russ, 2026-10-19: "Agreed, but let's write this down into the documentation on how reviews work so you don't forget.").
---

   4b. (russ, 2026-10-19: "Agreed, but let's write this down into the
      documentation on how reviews work so you don't forget.")
      One reviewer per step. The orchestrator keeps the same reviewer for all
      of a step's slice reviews and fix re-reviews (resumed with
      `SendMessage`, which keeps its context and its own earlier findings), so
      it can check its findings were fixed as meant and does not contradict an
      earlier round. The last whole-branch check before merge goes to a fresh
      reviewer, for an unanchored read. If a step runs long enough that the
      reviewer's context grows large, the orchestrator starts a fresh reviewer
      and hands it the open findings verbatim. Every fix brief carries each
      finding's file:line and concrete fix, never a summary label. The dispatch
      ledger compares review tokens per step before and after this rule
      (2026-10-19).
