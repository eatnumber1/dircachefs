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
index_text: Everything goes in the repository except what russ enumerated (Main's list: keys and credentials, screen answer keys, the Gemini quota source, handoffs, and in Main's reading his log); dcfs's own host config is generated from the repository by reviewed installers, which write only what dcfs owns (russ, 2026-11-07: "I've enumerated what I don't want in the repo, and everything else should be.").
---

**Everything goes in the repository except what russ enumerated** (russ,
2026-11-07: "I've enumerated what I don't want in the repo, and everything
else should be."). (Main's list, 2026-11-07:) out of the repository are keys
and credentials and the screen answer keys ([keys stay on this
machine](/docs/rules/process/keys-stay-on-this-machine.md)), the Gemini quota
source (what supplies the Gemini quota), and the handoffs and logs of Main
and of the foremen (`foreman-N.handoff.md`, Main's log). (Main's reading,
2026-11-07:) the rule is about the project's durable state; it does not move
caches, records a re-run re-derives (Bazel outputs, merge evidence, session
ids), scratch that still serves its one task. The maintainer's
`*.local.md` machine files stay out too (`AGENTS.local.md`, in russ's words:
"gitignored and never committed"). Anything else goes in the repository
without asking russ whether it may; what a change to it needs (review, gated
files, a binary blob's approval) is unchanged.

Handoffs stay out (russ, 2026-11-04: "Foreman handoffs should stay private.",
`docs/plan/notes/cold-boot-state-2026-11-04.md` section 2; the rest of russ's
answer, relayed by Main on 2026-11-07: "The initial prompts however need
periodic refinement in case a foreman is shut down and needs to be restarted
from nothing"), and so does Main's running log (Main's reading of that
ruling, 2026-11-07: it is session state like a handoff, unreviewed, and
carries routing and pool detail). (Main's reading, 2026-11-07:) the
repository will be public, and a handoff carries machine names, routing,
costs and the day-to-day running, is not reviewed and can hold the Gemini
quota source. Durable truth goes in the repository (briefs, rules, follow-up
rows, notes); a handoff is session state, a local cache that nobody reviews,
and a brief must restart its foreman from nothing. The handoffs checked in
before 2026-11-07 leave the tree in a slice of their own, once what cites
them has moved (Main, 2026-11-07).

dcfs's host config (its systemd user units, its crontab lines and its files
under `~/.config`), other than the exclusions above, is generated from the
repository too (russ, 2026-11-07, confirming Main's statement of it: "Yes
that's correct"), and installed by a reviewed installer, as
`tools/agents/cron.tsv` is by `tools/agents/cron_install.py`. A hand edit is
only a stopgap, with a follow-up row to bring it into the repository. Neither
the edit nor the installer needs a separate approval from russ. The rules
that keep a decision his still apply: user-level settings and every trust
entry, [gated
files](/docs/rules/process/russ-gated-files.md), [binary
blobs](/docs/rules/style/no-binary-blobs.md) and [new host
software](/docs/rules/process/no-host-installs.md); a permission denial stops
the work ([stop on denial](/docs/rules/process/stop-on-denial.md)). An
installer writes only what dcfs owns: `~/.config/dcfs/`, `dcfs-*` systemd
units and dcfs's own cron lines (russ, 2026-11-07: "... also remember that
~/.config is more than just dcfs. It's config for my entire user and
everything I do on the machine. So you do want to apply some care when
touching it."). (Main's decision, 2026-11-07:) an edit to shared tool config
under `~/.config` (`~/.config/opencode/opencode.json`, git config) also
changes russ's own use of those tools, so it merges only dcfs's keys, never
overwrites the file, keeps a backup, is reported to russ and never adds a
permission or trust entry.

**Open work is a row, and durable guidance is in the repository.** russ,
2026-12-11: "Make sure to keep a task list (we have a follow-ups directory
of tasks)". Each session's open work is a row in `docs/plan/followups/`.
And: "Remember that everything should be going into the repository, not your
private memory". A ruling of russ's goes into a rule file under
`docs/rules/`, verbatim, not only into a session's memory or `AGENTS.md`
(russ, 2026-12-11: "Make new rules if appropriate in the repository.
Don't just add to AGENTS.md").
