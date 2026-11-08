---
id: rule-chain-edits
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: chain-edits
order: 10
layout: block
title: Chain edits need no ask
index: process
index_order: 725
index_text: Main changes the model chain file without asking russ, saying what changed and why (russ, 2026-10-24).
---

Main changes the model chain file without asking russ (russ, 2026-10-24: "Go
ahead and change the model chains. No need to ask me."): chain changes follow
from screen results and pool availability, which Main already weighs. (Main's
practice:) Main keeps a dated backup of the file, cites the evidence in a
comment at its top, checks it with
`python3 -I tools/agents/model_chain.py show`, and tells russ what changed.
"No need to ask" is about russ's approval, not review (Main's reading,
2026-11-05): a chain kept in the repository changes by a reviewed, landed
commit like any other file. Other host config follows [default to the
repository](/docs/rules/process/default-to-the-repo.md) (russ, 2026-11-07,
replacing Main's 2026-10-24 note that it needed his approval).
