---
id: rule-design-from-intent
kind: local
mechanized: none
audience: [author, correctness, protocol, orchestrator]
strength: rule
section: design-from-intent
order: 10
layout: block
title: Design from the intent
index: process
index_order: 745
index_text: A design, or a change to a rule or gate, states its intent and the costs russ named, lists its requirements, models the property before the mechanism, and is checked against the intent; a second occurrence of a problem class is a design trigger, not a patch (russ, 2026-10-29: "it's making design like code").
---

A design must state the intent, the requirements, the property and the check.
The model of the property must come before the code. The author must check the
design against the intent instead of a metric. When a problem returns after a
patch, an author must write a design instead of a second patch.

<!-- background -->

**A design, or a change to a rule or a gate, starts from its intent.** Before
the mechanism, write four things, each in a sentence or a short list:

1. The intent: the goal it serves, and the costs russ named for it.
2. The requirements: what any solution must meet. They come from the intent,
   not from the first mechanism that comes to mind.
3. The property: the intended property, modelled before the code that enforces
   it, in `formal/`, under
   [formal model everything](/docs/rules/process/formal-model-everything.md).
4. The check: the proposal is checked against the intent, not against the
   number it moves. A patch that makes a count or a metric pass without meeting
   the intent is a proxy, and it is rejected.

A second occurrence of a problem class is a design trigger. The second patch to
the same class is not written; the class gets a design from its intent first.

Why: on 2026-10-29 the merge-count deadlock of `merge_lane` got proxy patches:
folding ledger commits into the count, a warning at 12, a push schedule, and a
large-tier run per merge. Each one optimized the count, not its intent, which
was that a bounded number of code merges land on main without a verified
large-tier pass (the bound was deleted on 2026-10-30, russ's ruling). russ
then had to state the requirements himself. Asked for the better first
answer, russ wrote: "What can we change to make it so that you would have
suggested a better solution the first time?" On documents as code: "documents
are code, and in this case, it's making design like code". And: "The more we
can lean into that, the better our designs will be. But I still need from you
sufficient abstraction for you to not lose sight of what we're trying to
achieve."

How to apply: a design, or a rule or gate change, carries its four items in its
design note before it is built. A review by a
different model family checks the simplest form and whether the proposal is a
proxy for the goal.

For a stateful or concurrent mechanism, the model is the first draft of the
design, and a design is not ready for russ to ratify until its model checks
its intent properties. A model's environment is the target architecture's,
not today's code: every assumption that holds only today (serialized
directory operations, for one) is listed in that model's README as
temporary, with the plan step that removes it (or "none numbered yet")
([where dcfs is going](/docs/design.md#where-dcfs-is-going)).

Every model's properties include the intent's liveness, not only the
mechanism's safety, and its environment includes every failure from incident
history. The test regime was designed in prose first, and russ found two
hazards in it (the time bound, and the deadlock under the maximum unverified
changes) that a model with intent liveness and a realistic environment would
have shown. The existing gate models are separate and mechanism-only, and the
model of the since-deleted bound on unverified merges had no red-main state
(russ, 2026-10-30: "OK", agreeing to Main's proposal).
