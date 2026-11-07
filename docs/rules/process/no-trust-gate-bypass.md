---
id: rule-no-trust-gate-bypass
kind: local
mechanized: none
audience: [orchestrator, author, correctness]
strength: rule
section: no-trust-gate-bypass
order: 10
layout: bullet
title: No way around the trust prompt
index: process
index_order: 413
index_text: In a workspace russ has not trusted, an agent gets that workspace's own permission rules only by russ accepting its trust prompt in person; no edit of the trust flag and no `--allowedTools` or `--settings` carrying those rules (russ, 2026-10-28); a fixed tool list per role is outside the ruling (russ, 2026-11-06).
---

**In a workspace russ has not trusted, an agent gets that workspace's own
permission rules (`permissions.allow` in its `.claude/settings.json`) only by
russ accepting its trust prompt in person** (russ, 2026-10-28: "don't automate
the trust prompts"). That rules out every route to the same result: editing
the trust flag in `~/.claude.json`, or passing those rules by `--allowedTools`
or `--settings`. When Main offered having `foreman.py` pass `--allowedTools`
as the narrowest option, russ asked: "How is option 3 _not_ doing exactly what
I told you not to do: automate the trust prompt?" A workaround is judged by
what it gets past, not by how. Settings at user level are russ's own decision.
A fixed tool list per role, such as `foreman.py`'s `CLAUDE_READ_ONLY_TOOLS`
and `CLAUDE_WRITE_TOOLS` passed by `claude_command`, is outside the ruling
(russ, 2026-11-06: "Fixed tool lists for each role does not violate trust
prompt automation"). Main's reading (2026-11-06): such a list is the
launcher's own, the same in every lane; an `--allowedTools` or `--settings`
built from a workspace's `.claude/settings.json` stays ruled out. The Gemini
CLI's own trust prompt is an exception russ made
([the Gemini CLI may skip its trust prompt](/docs/rules/process/no-trust-gate-bypass-gemini-cli.md)).
