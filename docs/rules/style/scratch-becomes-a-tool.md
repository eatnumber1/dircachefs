---
id: rule-scratch-becomes-a-tool
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: 1.11
order: 25
layout: block
title: Scratch becomes a tool when anything depends on it
index: code
index_order: 235
index_text: Scratch is temporary only while it serves the one task that made it; once anything durable depends on it, it is a tool under tools/ (russ, 2026-11-02).
---

**Scratch is temporary only while it serves the one task that made it** (russ,
2026-11-02: "we do need a rule about what gets checked in to prevent
'temporary' things being not actually temporary"). The moment anything
durable depends on it, it's a tool: it's checked in under `tools/`, obeys the
rules, and is reviewed. Durable dependence means a crontab line, a config
file, a handoff, a brief or prompt, a dashboard, another script, or a second
task reusing it.

This complements [while working, anything
goes](/docs/rules/style/anything-goes-while-working.md): anything goes in
scratch, but scratch does not outlive its one task. A handoff names
only repository tools ([handoffs cite repository
tools](/docs/rules/process/handoff-cites-repo-tools.md)); the same holds for
a crontab line and for a file under `~/.config/dcfs` or `~/.config/opencode`.
Evidence, 2026-11-02: the crontab ran `~/.cache/dcfs-trial/cf_daily.sh` daily
since 2026-10-23 and `~/.config/dcfs/wake-orchestrator.sh`, and the scheduled
checks ran `~/.cache/dcfs/foreman-11/pool_lines.py` every time; each is a
tool that was never checked in (rows F445 and F446). The check that fails on
such a name, and its known-violations list that only shrinks, is row F444;
this rule's `mechanized:` line names it when it exists.
