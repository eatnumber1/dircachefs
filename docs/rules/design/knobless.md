---
id: rule-knobless
kind: local
mechanized: none
audience: [author, correctness, orchestrator]
strength: rule
section: general-design
order: 30
layout: block
title: dcfs is knobless
index: code
index_order: 307
index_text: Every setting comes to russ for approval before it exists; dcfs decides from what it can observe instead of asking the user (russ, 2026-11-14: "I want all settings to come to me to approve. I want dcfs to be as "knbless" as possible. In nearly all cases we can decide better than the user can.").
---

**dcfs is knobless: a setting exists only with russ's approval, and otherwise
dcfs decides from what it can observe.** russ, 2026-11-14 (US Pacific): "I want
all settings to come to me to approve. I want dcfs to be as "knbless" as
possible. In nearly all cases we can decide better than the user can."

(Church's reading of Brooks's message 587, 2026-11-17, not russ's words:)
- A setting is one that a shipped dcfs binary (code under `dcfs/` outside
  `testonly` targets) defines and reads: a flag, a mount option, an environment
  variable or a file it reads, that a user or an administrator can set or change
  to alter what dcfs does. State dcfs observes in the kernel or the backing is
  not a setting, nor is a knob of the tests, the test harness, `bench/` or
  `tools/`. Before you add a setting or change what one does, ask russ, with
  what it decides and why dcfs cannot decide it from the backing, the kernel or
  its own state.
- Abseil's flags are approved as groups (russ, 2026-11-14: "All the debugging
  and logging flags can stay, and anything else from Abseil."). Which settings
  count, and russ's answer for each of today's, are recorded in plan step 26.48
  and its source, `docs/plan/notes/settings-inventory-2026-11-14.md`, neither
  landed yet.
- Plan step 26.48a, planned and not landed, is to build a check that fails on a
  setting russ has not approved. Until it lands no check enforces this rule; the
  review does.
