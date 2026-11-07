---
id: rule-no-trust-gate-bypass-gemini-cli
kind: local
mechanized: none
audience: [orchestrator, author, correctness]
strength: rule
section: no-trust-gate-bypass
order: 20
layout: bullet
title: The Gemini CLI may skip its trust prompt
index: process
index_order: 414
index_text: The Gemini CLI may run with its workspace trusted for that run, by `--skip-trust` or the variable it sets (russ, 2026-11-07: "You may use --skip-trust"); not a lasting trust entry, and every other CLI's trust, Claude Code's included, stays russ's.
---

**The Gemini CLI may run with its workspace trusted for that run** (russ,
2026-11-07: "You may use --skip-trust"; his message wrote the two hyphens as
one dash): by `--skip-trust` (`gemini --help`, Gemini CLI 0.63.0: "Trust the
current workspace for this session.") or by `GEMINI_CLI_TRUST_WORKSPACE=true`,
which is all the flag does (the CLI's bundle, 0.63.0). (Main's relay,
2026-11-07:) he gave it for Erlang's Gemini CLI backend; it covers the Gemini
CLI only. (Reading, not russ's words:) trust that outlives the run, such as an
entry in `~/.gemini/trustedFolders.json`, is not covered, and every other
CLI's trust, Claude Code's included, stays russ's, given in person as
[no way around the trust prompt](/docs/rules/process/no-trust-gate-bypass.md)
says.
