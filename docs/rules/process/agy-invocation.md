---
id: rule-agy-invocation
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: agy-invocation
order: 10
layout: block
title: Agy invocation
index: process
index_order: 590
index_with: route-before-dispatch
---

10. Invoking agy (learned 2026-10-18). Every agy job goes through
   `tools/agents/foreman.py` by the `dcfs-foreman` skill (rule 12): it holds
   the session open past agy's 30-minute print timeout and handles the hang
   on a non-JSON error. Foreman runs are always background (the Bash tool's
   `run_in_background: true`; russ, 2026-10-18: "I think those agy
   invocations were blocking for you"). The only direct calls are the usage
   reads, also run in the background: `agy -p '/usage'` is the one to use
   everywhere (the dashboard reader and foreman use it); `/quota` printed the
   same pools on 2026-10-19 (Gemini weekly and five-hour, Claude and GPT,
   Gemini 4 Argon) and adds nothing. Facts for foreman's own calls: the
   prompt is attached to `-p` with `=` (`-p="$(cat prompt.txt)"`, or a bare
   `-p --model` swallows the flag); `agy -p` ends when the model's turn ends
   and kills any background task it started, so foreman holds a stream-json
   session open until JOB-COMPLETE and the model is told to run everything in
   the foreground; `--mode auto` is not available on this account.
