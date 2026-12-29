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
index_text: Everything goes in the repository except what russ enumerated (Main's list: keys and credentials); dcfs's own host config is generated from the repository by reviewed installers, which write only what dcfs owns (russ, 2026-11-07: "I've enumerated what I don't want in the repo, and everything else should be.").
---

An agent must keep the durable state of the project in the repository. An
agent must record each ruling of russ in a rule file. The repository must not
contain a cache, a machine file or a scratch file. The repository must
contain the source of the host configuration of dcfs. An installer must not
change foreign configuration.

<!-- background -->

**Everything goes in the repository except what russ enumerated** (russ,
2026-11-07: "I've enumerated what I don't want in the repo, and everything
else should be."). (Main's list, 2026-11-07:) out of the repository are keys
and credentials ([keys stay on this
machine](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/process/keys-stay-on-this-machine.md)). (Main's reading,
2026-11-07:) the rule is about the project's durable state; it does not move
caches, records a re-run re-derives (Bazel outputs, merge evidence, session
ids), scratch that still serves its one task. The maintainer's
`*.local.md` machine files stay out too (`AGENTS.local.md`, in russ's words:
"gitignored and never committed"). Anything else goes in the repository
without asking russ whether it may; what a change to it needs (review, gated
files, a binary blob's approval) is unchanged.

dcfs's host config (its systemd user units, its crontab lines and its files
under `~/.config`), other than the exclusions above, is generated from the
repository too (russ, 2026-11-07, confirming Main's statement of it: "Yes
that's correct"), and installed by a reviewed installer, as
the git hooks are by `tools/bazel run //tools:install_hooks`. A hand edit is
only a stopgap, with a follow-up row to bring it into the repository. Neither
the edit nor the installer needs a separate approval from russ. The rules
that keep a decision his still apply: user-level settings and every trust
entry, [binary
blobs](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/style/no-binary-blobs.md) and [new host
software](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/process/no-host-installs.md). An
installer writes only what dcfs owns: `~/.config/dcfs/`, `dcfs-*` systemd
units and dcfs's own cron lines (russ, 2026-11-07: "... also remember that
~/.config is more than just dcfs. It's config for my entire user and
everything I do on the machine. So you do want to apply some care when
touching it."). (Main's decision, 2026-11-07:) an edit to shared tool config
under `~/.config` (git config, say) also changes russ's own use of those tools, so it merges only dcfs's keys, never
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
