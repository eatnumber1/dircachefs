---
id: rule-foreman-py-freeze
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: foreman-py-freeze
order: 10
layout: block
title: Freeze foreman.py
index: process
index_order: 495
index_text: tools/agents/foreman.py is frozen: fixes only. Every new foreman feature is written in the C++ foreman (F187), not added to foreman.py (russ, 2026-10-28: "You make the call", delegated to Main).
---

**`tools/agents/foreman.py` takes fixes only; new foreman features go in the
C++ foreman (F187).** russ, 2026-10-28, delegated the call to Main: "You make
the call." Main's reasoning: every Python feature added to `foreman.py` is more
code to port to the C++ foreman. This narrows [Python is
frozen](/docs/rules/style/freeze-python.md) (russ, 2026-10-25: "Existing tools
can get new Python code added") for this one tool. A change to `foreman.py` is
a fix to behaviour that is already there; anything new is written in the C++
foreman. Row F267 (`docs/plan/followups/F267.tsv`) tracks it.

**One-off exceptions.** Main approved one call into `tools/agents/admission.py`
from `foreman.py` (F430, 2026-11-04): the admission decision lives in its own
module with a CLI, and `foreman.py` gains only the hook that asks it, so that
perishable pools land near target at reset with no manual holds. The C++
foreman ports the call (F187's list: "call admission"). russ lifted the freeze
for F414 on 2026-11-05 (cloudflare-workers-ai off `FORBIDDEN_PROVIDERS`, its
quota guard on `cloudflare_meter.py`). russ counted the emergency check of
[scheduling principles](/docs/rules/process/scheduling-principles.md),
principle 11, as a fix (2026-11-20, relayed by Main in a message with no
number: "Yes, count it as a fix"): `foreman.py` gains that check; that
the C++ foreman ports it with the rest (F187's list) is the reading, not
russ's words. None of these sets a precedent.
