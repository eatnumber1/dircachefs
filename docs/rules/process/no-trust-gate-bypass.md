---
id: rule-no-trust-gate-bypass
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: no-trust-gate-bypass
order: 10
layout: bullet
title: No way around the trust prompt
index: process
index_order: 413
index_text: A workspace gets its permission rules only by russ accepting its trust prompt in person; no flag, setting or file edit gets the same result for him (russ, 2026-10-28).
---

**A workspace gets its permission rules only by russ accepting its trust
prompt in person** (russ, 2026-10-28: "don't automate the trust prompts").
That rules out every route to the same result, not only editing the trust
flag: when Main offered having `foreman.py` pass `--allowedTools` as the
narrowest option, russ asked: "How is option 3 _not_ doing exactly what I told
you not to do: automate the trust prompt?" A workaround is judged by what it
gets past, not by how. Settings at user level are russ's own decision.
