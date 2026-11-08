---
id: rule-default-to-the-repo
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: no-trust-gate-bypass
order: 40
layout: bullet
title: Default to the repository
index: process
index_order: 422
index_text: Everything goes in the repository except what russ enumerated: keys and credentials, screen answer keys, the Gemini quota source, and handoffs; host config that dcfs owns is generated from the repository and installed by reviewed installers (russ, 2026-11-07: "I've enumerated what I don't want in the repo, and everything else should be.").
---

**Everything goes in the repository except what russ enumerated** (russ,
2026-11-07: "I've enumerated what I don't want in the repo, and everything
else should be."). (Main's list, 2026-11-07:) out of the repository are keys
and credentials and the screen answer keys ([keys stay on this
machine](/docs/rules/process/keys-stay-on-this-machine.md)), the Gemini quota
source, and the handoffs of Main and of the foremen. Anything else is in the
repository without asking russ, so a question whether something may go in is
settled by this list.

Handoffs stay out (russ, 2026-11-04: "Foreman handoffs should stay private.",
`docs/plan/notes/cold-boot-state-2026-11-04.md` section 2; the rest of russ's
answer, relayed by Main on 2026-11-07: "The initial prompts however need
periodic refinement in case a foreman is shut down and needs to be restarted
from nothing"). (Main's reading, 2026-11-07:) the repository will be public,
and a handoff carries machine names, routing, costs and the day-to-day
running, is not reviewed and can hold the Gemini quota source. Durable truth
goes in the repository (briefs, rules, follow-up rows, notes); a handoff is
session state, a local cache that nobody reviews, and a brief must restart
its foreman from nothing.

Host config is generated from the repository too (russ, 2026-11-07,
confirming Main's statement of it: "Yes that's correct"): systemd user
units, crontab lines and `~/.config` files other than the exclusions above
are generated from the repository and installed by a reviewed installer, as
`tools/agents/cron.tsv` is by `tools/agents/cron_install.py`. A hand edit is
only a stopgap, with a follow-up row to bring it into the repository. Such an
edit needs no separate approval from russ; his approval covers only what is
on his list, or what the permission classifier stops. An installer writes
only what dcfs owns: `~/.config/dcfs/`, `dcfs-*` systemd units and dcfs's own
cron lines (russ, 2026-11-07: "... also remember that ~/.config is more than
just dcfs. It's config for my entire user and everything I do on the
machine. So you do want to apply some care when touching it."). (Main's
decision, 2026-11-07:) an edit to shared tool config (`opencode.json`,
`~/.claude/settings.json`, `~/.gemini/`, git config) also changes russ's own
use of those tools, so it merges only dcfs's keys, never overwrites the file,
keeps a backup and is reported to russ.
