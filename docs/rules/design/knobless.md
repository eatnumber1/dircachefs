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
index_text: Every setting comes to russ for approval before it exists; dcfs decides from what it can observe instead of asking the user (russ, 2026-11-14: "I want dcfs to be as "knbless" as possible. In nearly all cases we can decide better than the user can.").
---

**dcfs is knobless: a setting exists only with russ's approval, and
otherwise dcfs decides from what it can observe.** russ, 2026-11-14 (US
Pacific): "I want all settings to come to me to approve. I want dcfs to be
as "knbless" as possible. In nearly all cases we can decide better than the
user can."

(Church's reading of Brooks's message 587, 2026-11-17, not russ's words:)
- A setting is anything a user or an administrator can change to alter
  what dcfs does: a flag, a mount option, an environment variable or a
  file dcfs reads for it. Before you add one, ask russ, with what it
  decides and why dcfs cannot decide it from the backing, the kernel or
  its own state.
- Plan step 26.48a builds the ratchet: `tools/settings_allowlist.txt`
  holds one line per approved setting, `NAME<TAB>russ, DATE: "quote"`,
  the list only shrinks without a new approval, and
  `//tools:settings_allowlist_test` fails on a setting missing from it.
  Abseil's own flags (logging and debugging) are exempt as one group
  (russ, 2026-11-14: "All the debugging and logging flags can stay, and
  anything else from Abseil.").
- Which of today's settings stay is russ's answer per setting, recorded
  in plan step 26.48 and its source,
  `docs/plan/notes/settings-inventory-2026-11-14.md`.
